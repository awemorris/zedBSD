/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * SPIR-V parser producing a SCALAR IR (see ir.h).
 *
 * The opcode and enumerant numbers are from the public Khronos SPIR-V
 * specification.  Every IR value is one 32-bit scalar -- a float, an integer
 * or a Boolean; a SPIR-V vector is a group of up to four IR values, one per
 * component, and a matrix a group of up to sixteen, column after column.
 * That is what lets the operations that only rearrange components --
 * OpCompositeConstruct, OpCompositeExtract, OpVectorShuffle, OpTranspose,
 * OpBitcast, component access chains -- be lowered exactly: they emit no IR
 * at all, they only name which scalar is which.
 *
 * Structured selection (OpSelectionMerge, OpBranchConditional, OpBranch,
 * OpPhi, OpKill, OpReturn) is IF-CONVERTED: the blocks are lowered in their
 * order, each under a predicate -- the IR Boolean of the channels that run
 * it, built from the conditions of the branches that lead to it -- and every
 * block runs for every channel.  That is exact because nothing a block does
 * is visible outside it except through a store, a phi or a discard, and each
 * of those takes the predicate: a store keeps the old value where the
 * predicate is false (SELECT), a phi selects by the predicates of its edges,
 * a discard discards only where its predicate is true.  An OpSwitch with a
 * 32-bit selector is a set of edges the same way: each case's edge is taken
 * where the selector equals one of its literals, the default's where it
 * equals none (the construct spirv-opt's merge-return pass wraps a function
 * body in is an OpSwitch with the default target alone).
 *
 * A structured loop (OpLoopMerge) keeps the same model inside one pass of
 * its body, and the IR runs the body again (LOOP_BEGIN .. LOOP_END) while
 * any channel is still in the loop.  What one pass leaves to the next lives
 * in loop variables, IR values the parser moves into before the loop and
 * again at the back edge (MOVE): the channels still in the loop (`active`,
 * the predicate of the header), each header phi, and each component of a
 * local variable or an output that held a value when the loop began.  A
 * break is an edge to the merge block and a continue an edge to the continue
 * target, like any edge; the back edge's predicate is the channels that go
 * round again, and the merge block runs for the channels that entered the
 * loop.  A value made inside a loop is not read after it (such a module is
 * refused), except through a loop variable.
 *
 * Function-storage variables are not memory.  A load reads the value of the
 * latest store to that component, merged with the older one under the
 * predicate of the storing block: the parser keeps, per local variable and
 * component, the IR value currently stored there (store-to-load forwarding).
 * A component that was never stored has an undefined value (a variable
 * without an initializer) and reads as zero bits.  An output read back by
 * the shader gives the value last written to it the same way.
 *
 * Push constants and uniform blocks are memory the draw delivers with the
 * push data: a load reads words at byte offsets the access chain works out
 * from the Offset, ArrayStride, MatrixStride and ColMajor / RowMajor
 * decorations.  One array index of such a chain may be dynamic: every
 * element of the array is loaded and the one the index names is selected
 * channel by channel.
 *
 * Inside a function body an instruction with execution semantics that is not
 * lowered FAILS the parse (ENOTSUP, with a diagnostic) -- it is never skipped,
 * because a skipped instruction is a different shader.  The same holds for
 * decorations: the ones that place or identify data are interpreted, the ones
 * listed as having no effect on this lowering are ignored by name, and any
 * other decoration is refused.  EINVAL is kept for malformed modules.
 */

#include "spirv.h"
#include <drivers/kapi/kcrt.h>

#include <drivers/kapi/kmem.h>

#include <uapi/errno.h>

/* SPIR-V module header (Khronos SPIR-V spec, section 2.3). */
#define SPIRV_MAGIC 0x07230203U

/* The words of the module header; the first instruction follows them. */
#define SPIRV_HEADER_WORDS 5U

/* The largest id bound the parser accepts. */
#define SPIRV_MAX_BOUND 65536U

/* Opcodes (Khronos SPIR-V spec, section 3.37). */
#define OP_NOP 0U
#define OP_UNDEF 1U
#define OP_SOURCE_CONTINUED 2U
#define OP_SOURCE 3U
#define OP_SOURCE_EXTENSION 4U
#define OP_NAME 5U
#define OP_MEMBER_NAME 6U
#define OP_STRING 7U
#define OP_LINE 8U
#define OP_EXTENSION 10U
#define OP_EXT_INST_IMPORT 11U
#define OP_EXT_INST 12U
#define OP_MEMORY_MODEL 14U
#define OP_ENTRY_POINT 15U
#define OP_EXECUTION_MODE 16U
#define OP_CAPABILITY 17U
#define OP_TYPE_VOID 19U
#define OP_TYPE_BOOL 20U
#define OP_TYPE_INT 21U
#define OP_TYPE_FLOAT 22U
#define OP_TYPE_VECTOR 23U
#define OP_TYPE_MATRIX 24U
#define OP_TYPE_IMAGE 25U
#define OP_TYPE_SAMPLER 26U
#define OP_TYPE_SAMPLED_IMAGE 27U
#define OP_TYPE_ARRAY 28U
#define OP_TYPE_RUNTIME_ARRAY 29U
#define OP_TYPE_STRUCT 30U
#define OP_TYPE_POINTER 32U
#define OP_TYPE_FUNCTION 33U
#define OP_CONSTANT_TRUE 41U
#define OP_CONSTANT_FALSE 42U
#define OP_CONSTANT 43U
#define OP_CONSTANT_COMPOSITE 44U
#define OP_CONSTANT_NULL 46U
#define OP_FUNCTION 54U
#define OP_FUNCTION_END 56U
#define OP_VARIABLE 59U
#define OP_LOAD 61U
#define OP_STORE 62U
#define OP_ACCESS_CHAIN 65U
#define OP_IMAGE_TEXEL_POINTER 60U
#define OP_DECORATE 71U
#define OP_MEMBER_DECORATE 72U
#define OP_VECTOR_SHUFFLE 79U
#define OP_COMPOSITE_CONSTRUCT 80U
#define OP_COMPOSITE_EXTRACT 81U
#define OP_COMPOSITE_INSERT 82U
#define OP_COPY_OBJECT 83U
#define OP_TRANSPOSE 84U
#define OP_IMAGE_SAMPLE_IMPLICIT_LOD 87U
#define OP_IMAGE_SAMPLE_EXPLICIT_LOD 88U
#define OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD 89U
#define OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD 90U
#define OP_IMAGE_SAMPLE_PROJ_IMPLICIT_LOD 91U
#define OP_IMAGE_SAMPLE_PROJ_EXPLICIT_LOD 92U
#define OP_IMAGE_SAMPLE_PROJ_DREF_IMPLICIT_LOD 93U
#define OP_IMAGE_SAMPLE_PROJ_DREF_EXPLICIT_LOD 94U
#define OP_IMAGE_FETCH 95U
#define OP_IMAGE_GATHER 96U
#define OP_IMAGE_DREF_GATHER 97U
#define OP_IMAGE 100U
#define OP_IMAGE_QUERY_SIZE_LOD 103U
#define OP_IMAGE_QUERY_SIZE 104U
#define OP_IMAGE_QUERY_LOD 105U
#define OP_IMAGE_QUERY_LEVELS 106U
#define OP_IMAGE_READ 98U
#define OP_IMAGE_WRITE 99U
#define OP_IMAGE_QUERY_SAMPLES 107U
#define OP_CONVERT_F_TO_U 109U
#define OP_CONVERT_F_TO_S 110U
#define OP_CONVERT_S_TO_F 111U
#define OP_CONVERT_U_TO_F 112U
#define OP_BITCAST 124U
#define OP_U_CONVERT 113U
#define OP_S_CONVERT 114U
#define OP_SNEGATE 126U
#define OP_FNEGATE 127U
#define OP_IADD 128U
#define OP_FADD 129U
#define OP_ISUB 130U
#define OP_FSUB 131U
#define OP_IMUL 132U
#define OP_FMUL 133U
#define OP_UDIV 134U
#define OP_SDIV 135U
#define OP_FDIV 136U
#define OP_UMOD 137U
#define OP_SREM 138U
#define OP_SMOD 139U
#define OP_FREM 140U
#define OP_FMOD 141U
#define OP_VECTOR_TIMES_SCALAR 142U
#define OP_MATRIX_TIMES_SCALAR 143U
#define OP_VECTOR_TIMES_MATRIX 144U
#define OP_MATRIX_TIMES_VECTOR 145U
#define OP_MATRIX_TIMES_MATRIX 146U
#define OP_OUTER_PRODUCT 147U
#define OP_DOT 148U
#define OP_ANY 154U
#define OP_ALL 155U
#define OP_LOGICAL_EQUAL 164U
#define OP_LOGICAL_NOT_EQUAL 165U
#define OP_LOGICAL_OR 166U
#define OP_LOGICAL_AND 167U
#define OP_LOGICAL_NOT 168U
#define OP_SELECT 169U
#define OP_IEQUAL 170U
#define OP_INOT_EQUAL 171U
#define OP_UGREATER_THAN 172U
#define OP_SGREATER_THAN 173U
#define OP_UGREATER_THAN_EQUAL 174U
#define OP_SGREATER_THAN_EQUAL 175U
#define OP_ULESS_THAN 176U
#define OP_SLESS_THAN 177U
#define OP_ULESS_THAN_EQUAL 178U
#define OP_SLESS_THAN_EQUAL 179U
#define OP_FORD_EQUAL 180U
#define OP_FUNORD_EQUAL 181U
#define OP_FORD_NOT_EQUAL 182U
#define OP_FUNORD_NOT_EQUAL 183U
#define OP_FORD_LESS_THAN 184U
#define OP_FUNORD_LESS_THAN 185U
#define OP_FORD_GREATER_THAN 186U
#define OP_FUNORD_GREATER_THAN 187U
#define OP_FORD_LESS_THAN_EQUAL 188U
#define OP_FUNORD_LESS_THAN_EQUAL 189U
#define OP_FORD_GREATER_THAN_EQUAL 190U
#define OP_FUNORD_GREATER_THAN_EQUAL 191U
#define OP_SHIFT_RIGHT_LOGICAL 194U
#define OP_SHIFT_RIGHT_ARITHMETIC 195U
#define OP_SHIFT_LEFT_LOGICAL 196U
#define OP_BITWISE_OR 197U
#define OP_BITWISE_XOR 198U
#define OP_BITWISE_AND 199U
#define OP_NOT 200U
#define OP_DPDX 207U
#define OP_DPDY 208U
#define OP_FWIDTH 209U
#define OP_DPDX_FINE 210U
#define OP_DPDY_FINE 211U
#define OP_FWIDTH_FINE 212U
#define OP_DPDX_COARSE 213U
#define OP_DPDY_COARSE 214U
#define OP_FWIDTH_COARSE 215U
#define OP_PHI 245U
#define OP_LOOP_MERGE 246U
#define OP_SELECTION_MERGE 247U
#define OP_LABEL 248U
#define OP_BRANCH 249U
#define OP_BRANCH_CONDITIONAL 250U
#define OP_SWITCH 251U
#define OP_KILL 252U
#define OP_RETURN 253U
#define OP_UNREACHABLE 255U
#define OP_NO_LINE 317U
#define OP_MODULE_PROCESSED 330U

/* Opcodes of compute shaders (spirv-compute.inc). */
#define OP_ARRAY_LENGTH 68U
#define OP_CONTROL_BARRIER 224U
#define OP_MEMORY_BARRIER 225U
#define OP_ATOMIC_LOAD 227U
#define OP_ATOMIC_STORE 228U
#define OP_ATOMIC_EXCHANGE 229U
#define OP_ATOMIC_COMPARE_EXCHANGE 230U
#define OP_ATOMIC_I_INCREMENT 232U
#define OP_ATOMIC_I_DECREMENT 233U
#define OP_ATOMIC_I_ADD 234U
#define OP_ATOMIC_I_SUB 235U
#define OP_ATOMIC_S_MIN 236U
#define OP_ATOMIC_U_MIN 237U
#define OP_ATOMIC_S_MAX 238U
#define OP_ATOMIC_U_MAX 239U
#define OP_ATOMIC_AND 240U
#define OP_ATOMIC_OR 241U
#define OP_ATOMIC_XOR 242U
#define OP_EXECUTION_MODE_ID 331U
#define OP_GROUP_NON_UNIFORM_ELECT 333U

/* The group operations of a subgroup (spirv-subgroup.inc). */
#define OP_GROUP_NON_UNIFORM_ALL 334U
#define OP_GROUP_NON_UNIFORM_ANY 335U
#define OP_GROUP_NON_UNIFORM_ALL_EQUAL 336U
#define OP_GROUP_NON_UNIFORM_BROADCAST 337U
#define OP_GROUP_NON_UNIFORM_BROADCAST_FIRST 338U
#define OP_GROUP_NON_UNIFORM_BALLOT 339U
#define OP_GROUP_NON_UNIFORM_INVERSE_BALLOT 340U
#define OP_GROUP_NON_UNIFORM_BALLOT_BIT_EXTRACT 341U
#define OP_GROUP_NON_UNIFORM_BALLOT_BIT_COUNT 342U
#define OP_GROUP_NON_UNIFORM_BALLOT_FIND_LSB 343U
#define OP_GROUP_NON_UNIFORM_BALLOT_FIND_MSB 344U
#define OP_GROUP_NON_UNIFORM_SHUFFLE 345U
#define OP_GROUP_NON_UNIFORM_SHUFFLE_XOR 346U
#define OP_GROUP_NON_UNIFORM_SHUFFLE_UP 347U
#define OP_GROUP_NON_UNIFORM_SHUFFLE_DOWN 348U
#define OP_GROUP_NON_UNIFORM_IADD 349U
#define OP_GROUP_NON_UNIFORM_LOGICAL_XOR 364U
#define OP_GROUP_NON_UNIFORM_QUAD_BROADCAST 365U
#define OP_GROUP_NON_UNIFORM_QUAD_SWAP 366U

/* Opcodes of geometry shaders (spirv-geometry.inc). */
#define OP_EMIT_VERTEX 218U
#define OP_END_PRIMITIVE 219U

/* Storage classes (SPIR-V spec, section 3.7). */
#define SC_UNIFORM_CONSTANT 0U
#define SC_INPUT 1U
#define SC_UNIFORM 2U
#define SC_OUTPUT 3U
#define SC_PRIVATE 6U
#define SC_FUNCTION 7U
#define SC_PUSH_CONSTANT 9U
#define SC_STORAGE_BUFFER 12U
#define SC_WORKGROUP 4U

/* Decorations (SPIR-V spec, section 3.20). */
#define DEC_RELAXED_PRECISION 0U
#define DEC_BLOCK 2U
#define DEC_BUFFER_BLOCK 3U
#define DEC_ROW_MAJOR 4U
#define DEC_COL_MAJOR 5U
#define DEC_ARRAY_STRIDE 6U
#define DEC_MATRIX_STRIDE 7U
#define DEC_BUILTIN 11U
#define DEC_NO_PERSPECTIVE 13U
#define DEC_FLAT 14U
#define DEC_INVARIANT 18U
#define DEC_CENTROID 16U
#define DEC_LOCATION 30U
#define DEC_INDEX 32U
#define DEC_BINDING 33U
#define DEC_DESCRIPTOR_SET 34U
#define DEC_NO_CONTRACTION 42U
#define DEC_INPUT_ATTACHMENT_INDEX 43U
#define DEC_OFFSET 35U
#define DEC_NON_WRITABLE 24U
#define DEC_NON_READABLE 25U

/*
 * Decorations of a storage buffer's accesses that change nothing the lowering
 * does.
 */
#define DEC_RESTRICT 19U
#define DEC_ALIASED 20U
#define DEC_VOLATILE 21U
#define DEC_COHERENT 23U

/* BuiltIn values (SPIR-V spec, section 3.21). */
#define BUILTIN_POSITION 0U
#define BUILTIN_POINT_SIZE 1U
#define BUILTIN_FRAG_COORD 15U
#define BUILTIN_POINT_COORD 16U
#define BUILTIN_FRONT_FACING 17U
#define BUILTIN_VERTEX_INDEX 42U
#define BUILTIN_INSTANCE_INDEX 43U

/* The fragment built-ins only a parse with the GHCI features lowers. */
#define BUILTIN_SAMPLE_MASK 20U
#define BUILTIN_FRAG_DEPTH 22U

/* The fragment built-ins only a parse with their own features lowers. */
#define BUILTIN_SAMPLE_ID 18U
#define BUILTIN_FRAG_STENCIL_REF 5014U

/* The built-in inputs of a compute shader. */
#define BUILTIN_NUM_WORKGROUPS 24U
#define BUILTIN_WORKGROUP_ID 26U
#define BUILTIN_LOCAL_INVOCATION_ID 27U
#define BUILTIN_GLOBAL_INVOCATION_ID 28U
#define BUILTIN_LOCAL_INVOCATION_INDEX 29U

/*
 * The built-ins of a compute shader's subgroup.  A subgroup here is one
 * invocation, so they read as constants or as the invocation's place in its
 * workgroup.
 */
#define BUILTIN_SUBGROUP_SIZE 36U
#define BUILTIN_NUM_SUBGROUPS 38U
#define BUILTIN_SUBGROUP_ID 40U
#define BUILTIN_SUBGROUP_LOCAL_INVOCATION_ID 41U

/*
 * The ballots of the invocations of a subgroup at, from, after, up to and
 * before the invocation (any stage).
 */
#define BUILTIN_SUBGROUP_EQ_MASK 4416U
#define BUILTIN_SUBGROUP_GE_MASK 4417U
#define BUILTIN_SUBGROUP_GT_MASK 4418U
#define BUILTIN_SUBGROUP_LE_MASK 4419U
#define BUILTIN_SUBGROUP_LT_MASK 4420U

/* The view a multiview draw renders (SPV_KHR_multiview). */
#define BUILTIN_VIEW_INDEX 4440U

/* The built-ins of a geometry shader. */
#define BUILTIN_PRIMITIVE_ID 7U
#define BUILTIN_INVOCATION_ID 8U
#define BUILTIN_LAYER 9U
#define BUILTIN_VIEWPORT_INDEX 10U

/* Execution models (SPIR-V spec, section 3.3). */
#define EM_VERTEX 0U
#define EM_GEOMETRY 3U
#define EM_FRAGMENT 4U
#define EM_GL_COMPUTE 5U

/* GLSL.std.450 extended instruction numbers. */
#define GLSL_ROUND 1U
#define GLSL_ROUND_EVEN 2U
#define GLSL_TRUNC 3U
#define GLSL_FABS 4U
#define GLSL_SABS 5U
#define GLSL_FSIGN 6U
#define GLSL_SSIGN 7U
#define GLSL_FLOOR 8U
#define GLSL_CEIL 9U
#define GLSL_FRACT 10U
#define GLSL_RADIANS 11U
#define GLSL_DEGREES 12U
#define GLSL_SIN 13U
#define GLSL_COS 14U
#define GLSL_TAN 15U
#define GLSL_POW 26U
#define GLSL_EXP 27U
#define GLSL_LOG 28U
#define GLSL_EXP2 29U
#define GLSL_LOG2 30U
#define GLSL_SQRT 31U
#define GLSL_INVERSE_SQRT 32U
#define GLSL_DETERMINANT 33U
#define GLSL_MATRIX_INVERSE 34U
#define GLSL_FMIN 37U
#define GLSL_UMIN 38U
#define GLSL_SMIN 39U
#define GLSL_FMAX 40U
#define GLSL_UMAX 41U
#define GLSL_SMAX 42U
#define GLSL_FCLAMP 43U
#define GLSL_UCLAMP 44U
#define GLSL_SCLAMP 45U
#define GLSL_FMIX 46U
#define GLSL_STEP 48U
#define GLSL_SMOOTH_STEP 49U
#define GLSL_PACK_HALF_2X16 58U
#define GLSL_UNPACK_HALF_2X16 62U
#define GLSL_LENGTH 66U
#define GLSL_DISTANCE 67U
#define GLSL_CROSS 68U
#define GLSL_NORMALIZE 69U
#define GLSL_REFLECT 71U

/* GLSL.std.450 extended instruction numbers of the math part (spirv-math.inc). */
#define GLSL_ASIN 16U
#define GLSL_ACOS 17U
#define GLSL_ATAN 18U
#define GLSL_SINH 19U
#define GLSL_COSH 20U
#define GLSL_TANH 21U
#define GLSL_ASINH 22U
#define GLSL_ACOSH 23U
#define GLSL_ATANH 24U
#define GLSL_ATAN2 25U
#define GLSL_MODF 35U
#define GLSL_MODF_STRUCT 36U
#define GLSL_FMA 50U
#define GLSL_FREXP 51U
#define GLSL_FREXP_STRUCT 52U
#define GLSL_LDEXP 53U
#define GLSL_PACK_SNORM_4X8 54U
#define GLSL_PACK_UNORM_4X8 55U
#define GLSL_PACK_SNORM_2X16 56U
#define GLSL_PACK_UNORM_2X16 57U
#define GLSL_UNPACK_SNORM_2X16 60U
#define GLSL_UNPACK_UNORM_2X16 61U
#define GLSL_UNPACK_SNORM_4X8 63U
#define GLSL_UNPACK_UNORM_4X8 64U
#define GLSL_FACE_FORWARD 70U
#define GLSL_REFRACT 72U
#define GLSL_FIND_I_LSB 73U
#define GLSL_FIND_S_MSB 74U
#define GLSL_FIND_U_MSB 75U
#define GLSL_NMIN 79U
#define GLSL_NMAX 80U
#define GLSL_NCLAMP 81U

/* Opcodes of the math part (spirv-math.inc). */
#define OP_IADD_CARRY 149U
#define OP_ISUB_BORROW 150U
#define OP_UMUL_EXTENDED 151U
#define OP_SMUL_EXTENDED 152U
#define OP_IS_NAN 156U
#define OP_IS_INF 157U
#define OP_BIT_FIELD_INSERT 201U
#define OP_BIT_FIELD_S_EXTRACT 202U
#define OP_BIT_FIELD_U_EXTRACT 203U
#define OP_BIT_REVERSE 204U
#define OP_BIT_COUNT 205U

/* An IR value slot that names no value. */
#define NO_VALUE 0xFFFFFFFFU

/*
 * The predicate of a block every channel that entered the function runs:
 * the entry block and whatever every channel reaches again.
 */
#define PREDICATE_ALWAYS 0xFFFFFFFEU

/* The bits of a true Boolean, and of the floats 0, 0.5, 1, 2 and 3. */
#define BOOL_TRUE_BITS 0xFFFFFFFFU
#define FLOAT_ZERO_BITS 0x00000000U
#define FLOAT_HALF_BITS 0x3F000000U
#define FLOAT_ONE_BITS 0x3F800000U
#define FLOAT_TWO_BITS 0x40000000U
#define FLOAT_THREE_BITS 0x40400000U

/* The bits of log2(e), 1 / log2(e), pi / 180 and 180 / pi as floats. */
#define FLOAT_LOG2_E_BITS 0x3FB8AA3BU
#define FLOAT_LN_2_BITS 0x3F317218U
#define FLOAT_DEGREE_BITS 0x3C8EFA35U
#define FLOAT_RADIAN_BITS 0x42652EE1U

/* The deepest nesting of selection and loop constructs the parser follows. */
#define MAX_CONSTRUCT_DEPTH 32U

/*
 * The deepest nesting of loops the parser follows, and the entries the list
 * of the ended loops' value ranges starts with (it grows).
 */
#define MAX_LOOP_DEPTH 8U
#define CLOSED_LOOPS_FIRST 16U

/*
 * The most IR instructions a shader may lower to.  A longer stream is
 * refused before any backend sees it: every code generator's time and
 * space grow with it, and a stream this long comes from an expansion no
 * backend's code would hold, such as a uniform array of many elements read
 * through an index known only at run time (every element is loaded and
 * selected).  The shaders of the tree and of the compilers' tests lower to
 * at most about 1300.
 */
#define MAX_IR_INSTRUCTIONS 16384U

/* The most phis a loop header may have. */
#define MAX_LOOP_PHIS 32U

/*
 * The scan of a loop's instructions (drv_gpu_spirv_loop_stores()): a
 * variable the loop may write has LOOP_STORED in its entry; a pointer the
 * loop makes has its variable plus one.
 */
#define LOOP_STORED 0x80000000U

/*
 * What drv_gpu_spirv_loop_own() has found of a local: every pass of the
 * loop stores it whole before it reads it and nothing outside the loop
 * names it, or not so.
 */
#define LOOP_OWN 1U
#define LOOP_SHARED 2U

/* Access chains the loop scan follows to their variable. */
#define OP_IN_BOUNDS_ACCESS_CHAIN 66U
#define OP_PTR_ACCESS_CHAIN 67U
#define OP_IN_BOUNDS_PTR_ACCESS_CHAIN 70U

/*
 * The most members a structure type, or constituents a composite constant,
 * may have.  A table of them is allocated per structure as large as the
 * structure (struct drv_gpu_spirv_member, 28 bytes an entry), so the bound
 * only keeps one malformed declaration from asking for much: the default
 * uniform block a GL program is given has one member per uniform.
 */
#define MAX_MEMBERS 4096U

/* The most scalars a value may have: a 4 x 4 matrix. */
#define MAX_COMPONENTS 16U

/*
 * The most parts a block read through run-time indices may choose among: the
 * product of how many parts each index may pick.
 *
 * A read that selects loads every part and keeps the one the indices name, so
 * each scalar read costs one load and one selection per part, plus one
 * comparison per value of each index for the whole read: a mat4 of an array
 * of 64 is about 2100 instructions.  256 covers the 256 vec4 a GLSL ES 3.00
 * vertex shader may have as uniforms (MAX_VERTEX_UNIFORM_VECTORS); the
 * comparisons are held in a table the read allocates, 1 KiB at this bound.
 * A backend that reads blocks from memory has no such bound.
 */
#define MAX_DYNAMIC_ELEMENTS 256U

/* The most indices known only at run time one pointer may carry. */
#define MAX_STEPS 8U

/*
 * The most uniforms the elements of a shader's arrays of descriptors may add
 * past each array's first element.
 */
#define MAX_DESCRIPTOR_ELEMENTS 256U

/*
 * The most scalars a local variable holds, and the most interface slots (four
 * to a location) an output holds: what the parser keeps stored for them.
 */
#define MAX_VARIABLE_SLOTS 256U

/*
 * The most scalars a value of an array or a structure may have: as many as
 * a local holds.  A value of more than MAX_COMPONENTS is only named, copied,
 * taken apart, put together and stored -- nothing computes on it -- and its
 * scalars are kept in a table of its own (the record's `wide`).
 */
#define MAX_VALUE_SCALARS MAX_VARIABLE_SLOTS

/*
 * The most scalars a constant table holds: a local only ever stored one
 * composite constant (drv_gpu_spirv_find_tables()).  Its scalars are made
 * where they are read and take no register in between, so it may be larger
 * than a local that is computed: 256 vec4.
 */
#define MAX_TABLE_SCALARS 1024U

/* The deepest nesting of arrays and structures a type may have. */
#define MAX_TYPE_DEPTH 8U

/*
 * The deepest nesting a type declaration may have, counting every vector,
 * matrix, array, pointer and structure level (see
 * drv_gpu_spirv_type_nesting()).  Every walk of a type recurses at most this
 * deep, so a module cannot exhaust the stack with a chain of types; it is
 * twice what any walk that measures a type follows.
 */
#define MAX_DECLARED_TYPE_DEPTH (2U * MAX_TYPE_DEPTH)

/*
 * The most IR instructions the stream may hold at any moment.  The stream is
 * refused past MAX_IR_INSTRUCTIONS after each SPIR-V instruction; this bound
 * stops one instruction's lowering from growing the stream without limit
 * before that check is reached.
 */
#define MAX_IR_STREAM (4U * MAX_IR_INSTRUCTIONS)

/*
 * The interface locations a shader's own inputs and outputs may use: below the
 * generated ones.
 */
#define MAX_USER_LOCATION DRV_GPU_SHADER_LOCATION_VERTEX_INDEX

/* The OpVectorShuffle component index that means "undefined". */
#define SHUFFLE_UNDEFINED 0xFFFFFFFFU

/*
 * The IR instructions the stream starts with room for, per SPIR-V
 * instruction of the body: a four-component dot product is four multiplies
 * and three adds.  A longer lowering (a normalize, a mix, a phi of many
 * edges, a matrix product) grows the stream.
 */
#define IR_PER_INSTRUCTION 8U

/*
 * The image operands of a sample (Khronos SPIR-V spec, Image Operands) that are
 * lowered.
 */
#define IMAGE_OPERAND_BIAS 0x1U
#define IMAGE_OPERAND_LOD 0x2U
#define IMAGE_OPERAND_GRAD 0x4U
#define IMAGE_OPERAND_CONST_OFFSET 0x8U
#define IMAGE_OPERAND_SAMPLE 0x40U

/* The Dim of OpTypeImage. */
#define DIM_1D 0U
#define DIM_2D 1U
#define DIM_3D 2U
#define DIM_CUBE 3U
#define DIM_BUFFER 5U
#define DIM_SUBPASS_DATA 6U

/* An image type's Sampled operand of a storage image (SPIR-V spec, OpTypeImage). */
#define IMAGE_SAMPLED_STORAGE 2U

/* Pointer target kinds. */
#define PTR_NONE 0U
#define PTR_INPUT 1U
#define PTR_OUTPUT 2U
#define PTR_OUTPUT_BLOCK 3U /* gl_PerVertex: the members carry the builtins */
#define PTR_PUSH 4U
#define PTR_SAMPLER 5U
#define PTR_LOCAL 6U
#define PTR_UBO 7U
/* A storage buffer addressed at shader-computed byte offsets. */
#define PTR_SSBO 8U

/* A compute built-in supplied by the dispatch parameters. */
#define PTR_SYSTEM 9U

/* A workgroup variable stored in the group's shared memory. */
#define PTR_SHARED 10U

/* A geometry input whose array elements identify primitive vertices. */
#define PTR_VERTEX 11U

/*
 * A texel of a storage image an atomic works on (OpImageTexelPointer, only
 * with the GHCI features): `uniform` names the image, comp[0] the first of
 * three consecutive integers x, y and the layer.
 */
#define PTR_TEXEL 12U

/* What the scalars of a value are, as a type says. */
#define SCALAR_NONE 0U
#define SCALAR_FLOAT 1U
#define SCALAR_INT 2U
#define SCALAR_BOOL 3U

/*
 * What a SPIR-V id is.
 *
 * Every id starts as ID_NONE; the declaration or instruction that defines it
 * sets the kind once.
 */
enum drv_gpu_spirv_id_kind {
	ID_NONE = 0,
	ID_TYPE_VOID,
	ID_TYPE_BOOL,
	ID_TYPE_INT,
	ID_TYPE_FLOAT,
	ID_TYPE_VECTOR,
	ID_TYPE_MATRIX,
	ID_TYPE_IMAGE,
	ID_TYPE_SAMPLER,
	ID_TYPE_SAMPLED_IMAGE,
	ID_TYPE_ARRAY,
	ID_TYPE_STRUCT,
	ID_TYPE_POINTER,
	ID_TYPE_FUNCTION,

	/*
	 * A scalar int, float or Boolean constant, or an undefined scalar or
	 * vector read as zero in every component.
	 */
	ID_CONSTANT,

	/*
	 * A vector or matrix constant: members[] names the constituent
	 * constants.
	 */
	ID_CONSTANT_COMPOSITE,

	/*
	 * The null constant of a matrix, array or structure type: every
	 * scalar of the type is zero (a scalar or vector null constant is an
	 * ID_CONSTANT of zero).
	 */
	ID_CONSTANT_NULL,

	/*
	 * A block label: comp[0] is the predicate of the block once it is
	 * reached.
	 */
	ID_LABEL,

	/* An OpVariable. */
	ID_VARIABLE,

	/* An OpAccessChain result. */
	ID_POINTER,

	/*
	 * A float, integer or Boolean scalar, vector or matrix value: comp[]
	 * names the IR scalars.
	 */
	ID_VALUE,

	/* A loaded combined image sampler. */
	ID_SAMPLED_IMAGE,

	/* Names the imported extended instruction set. */
	ID_EXT_SET
};

/*
 * What the parser knows about one member of a structure type, or one
 * constituent of a composite constant.
 *
 * A structure's members carry the decorations OpMemberDecorate gives them,
 * which the module states before the structure itself; a composite
 * constant's entries carry only the constituent's id.  Entries live in the
 * table of the id they belong to until the parse ends.
 */
struct drv_gpu_spirv_member {
	/* The member's type id, or the constituent's id. */
	uint32_t type;

	/* The member's Offset, and whether it has one. */
	uint32_t offset;
	uint8_t has_offset;

	/*
	 * The member's builtin plus one; zero when the member is not a builtin.
	 */
	uint32_t builtin;

	/* A matrix member's MatrixStride, and whether it is RowMajor. */
	uint32_t matrix_stride;
	uint8_t row_major;

	/*
	 * An interface block member decorated Flat, NoPerspective, or Centroid
	 * (the last only with the GHCI features).
	 */
	uint8_t flat;
	uint8_t noperspective;
	uint8_t centroid;
};

/*
 * What the parser knows about one SPIR-V id.
 *
 * The parser holds one per id below the module's bound for the length of one
 * parse; the record of a local variable also carries the scalars currently
 * stored in it.
 */
struct drv_gpu_spirv_id {
	/* An enum drv_gpu_spirv_id_kind. */
	uint8_t kind;

	/* Int or float bit width. */
	uint8_t width;

	/*
	 * Vector component count; matrix column count; struct member count;
	 * composite constant constituent count; value component count.
	 */
	uint32_t count;

	uint8_t ptr_kind;
	uint8_t has_location;
	uint8_t has_binding;
	uint8_t has_set;
	uint8_t has_builtin;

	/*
	 * A variable decorated Flat: a fragment input the draw sets up as its
	 * provoking vertex's value.
	 */
	uint8_t flat;

	/*
	 * A variable decorated NoPerspective: a fragment input interpolated
	 * linearly in screen space.
	 */
	uint8_t noperspective;

	/*
	 * A result decorated NoContraction (GLSL's precise): the instructions
	 * it is lowered to are marked so (drv_gpu_spirv_mark_no_contraction()).
	 */
	uint8_t no_contraction;

	/*
	 * An image type: its Dim, whether it is Arrayed and whether it is
	 * multisampled (MS).
	 */
	uint8_t image_dim;
	uint8_t image_arrayed;
	uint8_t image_ms;

	/*
	 * An image type: its Sampled operand (1 with a sampler, 2 a storage
	 * image) and its Image Format.
	 */
	uint8_t image_sampled;
	uint8_t image_format;

	/*
	 * A variable decorated Centroid, and its InputAttachmentIndex plus one
	 * (zero when undecorated); recorded only with the GHCI features.
	 */
	uint8_t centroid;
	uint32_t input_attachment_index;

	/* A structure type decorated BufferBlock: a storage buffer's block. */
	uint8_t buffer_block;

	/*
	 * A fragment output's Index decoration: 1 is the second colour of a
	 * dual-source blend.
	 */
	uint8_t index;

	/* Pointer type or variable storage class. */
	uint16_t storage;

	/* Element, pointee, column or value type id. */
	uint32_t type;

	uint32_t location;
	uint32_t binding;
	uint32_t set;
	uint32_t builtin;

	/* Constant bits. */
	uint32_t constant;

	/*
	 * Array types: the element count and the ArrayStride in bytes (0 when
	 * undecorated).
	 */
	uint32_t length;
	uint32_t stride;

	/*
	 * A type: how deeply it nests, every vector, matrix, array, pointer and
	 * structure level counted (drv_gpu_spirv_type_nesting()); set when the
	 * type is declared.
	 */
	uint8_t nesting;

	/*
	 * A type, once measured (drv_gpu_spirv_type_measure()): `measured` is 1
	 * when it is made of scalars, 2 when it is not, 0 before the first
	 * measure; `measured_scalars` and `measured_locations` are its scalars
	 * and interface locations, and `measured_depth` how deeply its arrays
	 * and structures nest.  A declared type never changes, so its first
	 * measure holds for the rest of the parse.
	 */
	uint8_t measured;
	uint8_t measured_depth;
	uint32_t measured_scalars;
	uint32_t measured_locations;

	/*
	 * A type: whether it holds a 16-bit integer at any depth, 1 when not,
	 * 2 when it does, 0 before it is first asked
	 * (drv_gpu_spirv_type_int16_anywhere()).
	 */
	uint8_t int16_state;

	/*
	 * A type: its bytes in shared memory's layout once measured
	 * (drv_gpu_spirv_shared_bytes(), 0 when it is not laid out), and
	 * whether it has been (`shared_measured` nonzero).
	 */
	uint8_t shared_measured;
	uint32_t shared_size;

	/*
	 * Uniform blocks and storage buffers: the index of the block in the
	 * IR's uniform list; an array of descriptors: of its first element's,
	 * and once a pointer chose a constant element, of that element's.
	 */
	uint32_t uniform;

	/*
	 * An array of descriptors (its variable, and the pointers and loaded
	 * combined image samplers made from it): the elements it has, each a
	 * uniform of its own, from the first element's `uniform` on; zero for
	 * anything else.  The first index of a chain into it chooses the
	 * element (`descriptor_chosen`): a constant index gives
	 * `descriptor_element`; an index known only at run time sets
	 * `descriptor_dynamic` and keeps its IR integer in `descriptor_index`,
	 * which the instruction that uses the pointer or the image resolves
	 * (spirv-descriptor.inc).
	 */
	uint32_t descriptor_count;
	uint8_t descriptor_chosen;
	uint8_t descriptor_dynamic;
	uint32_t descriptor_element;
	uint32_t descriptor_index;

	/*
	 * A structure type: its members' types and decorations; a composite
	 * constant: its constituents' ids, as the `type` of each entry.  The table
	 * belongs to this record alone: it is allocated when the first member is
	 * named, grown to the highest member named, and released with the id
	 * table; `member_capacity` entries of it are valid.
	 */
	struct drv_gpu_spirv_member *members;
	uint32_t member_capacity;

	/*
	 * The scalars of a value (a label's predicate, a constant's first use).
	 */
	uint32_t comp[MAX_COMPONENTS];

	/*
	 * The scalars of a value of more than MAX_COMPONENTS (an array or a
	 * structure), `count` of them, in place of `comp`: allocated when the
	 * value is declared and released with the id table; NULL otherwise.
	 */
	uint32_t *wide;

	/*
	 * A local variable or an output: the run of the parser's slots that
	 * holds what is currently stored in it -- a local's scalars in order,
	 * an output's four slots to a location (see
	 * drv_gpu_spirv_variable_slot()).
	 */
	uint32_t first_slot;
	uint32_t slot_count;

	/*
	 * A local variable that is a constant table: the composite constant
	 * every store to it stores (drv_gpu_spirv_find_tables()); 0 for any
	 * other.  A table has no slots.
	 */
	uint32_t table;

	/*
	 * Pointers (variables and access chains): the OpVariable the pointer
	 * leads to.
	 */
	uint32_t var;

	/* The type id of what the pointer addresses now. */
	uint32_t pointee;

	/* The struct member selected, or -1. */
	int32_t member;

	/*
	 * A pointer into a local, an input or an output: the first scalar it
	 * addresses, or -1 for 0.
	 */
	int32_t component;

	/*
	 * A pointer into push constants or a uniform block: the byte offset of
	 * what it addresses, the bytes between the components of an addressed
	 * vector, and the layout of an addressed matrix.
	 */
	uint32_t byte_offset;
	uint32_t component_stride;
	uint32_t matrix_stride;
	uint8_t row_major;

	/*
	 * A pointer into push constants, a uniform block, a local, an input or
	 * an output: the number of its last index known only at run time plus
	 * one (struct drv_gpu_spirv_step), 0 for none.
	 */
	uint32_t steps;

	/*
	 * The one byte offset known only at run time a pointer into a storage
	 * buffer or shared memory carries: the IR integer of the index
	 * (NO_VALUE for none) and the bytes between two parts.
	 */
	uint32_t dynamic_index;
	uint32_t dynamic_stride;

	/*
	 * A pointer into a geometry shader's per-vertex input:
	 * nonzero once the chain's first index chose the input vertex; the
	 * vertex's number when that index is a constant; and the IR integer of
	 * the number when it is chosen at run time (NO_VALUE for a constant).
	 */
	uint8_t vertex_chosen;
	uint32_t vertex;
	uint32_t vertex_index;
};

/*
 * One control-flow edge of the body, from a block's terminator to a block.
 *
 * `predicate` is the IR Boolean of the channels that take the edge, or
 * PREDICATE_ALWAYS.  The parser keeps every edge until the parse ends: the
 * target's predicate and its phis are built from them.
 */
struct drv_gpu_spirv_edge {
	uint32_t from;
	uint32_t to;
	uint32_t predicate;
};

/*
 * One selection or loop construct the walk is inside: from its header to
 * its merge block.
 *
 * Every channel that runs the header of a selection reaches the merge
 * block unless a block inside returns or branches out past the merge;
 * `leaky` records that, and then the merge block's predicate is built from
 * its edges instead of being the header's.  A discard does not leak: a
 * discarded pixel keeps running and only its render-target write is
 * dropped.  A loop's merge block always runs for the channels that entered
 * the loop (`loop` nonzero; see struct drv_gpu_spirv_loop).
 */
struct drv_gpu_spirv_construct {
	uint32_t merge;
	uint32_t predicate;
	int leaky;
	int loop;
};

/*
 * One structured loop the walk is inside, from its header to its merge
 * block.
 *
 * It lives in the parser's loop stack while the walk is inside the loop;
 * the value range it covers stays in the closed list after it (a value made
 * in that range is not read after the loop).
 */
struct drv_gpu_spirv_loop {
	/* The header, merge and continue target labels. */
	uint32_t header;
	uint32_t merge;
	uint32_t continue_target;

	/* The channels that entered the loop: the merge block's predicate. */
	uint32_t entry_predicate;

	/*
	 * The loop variable of the channels still in the loop: the header's
	 * predicate.
	 */
	uint32_t active;

	/* The construct stack depth of the loop's own construct entry. */
	uint32_t construct;

	/*
	 * The first IR value made inside the body (the value count at
	 * LOOP_BEGIN).
	 */
	uint32_t first_value;

	/*
	 * Nonzero once LOOP_BEGIN is emitted, and once the back edge closed the
	 * body.
	 */
	int begun;
	int closed;

	/*
	 * The header phis: the result id and the value id the back edge brings.
	 */
	uint32_t phi_count;
	uint32_t phi_result[MAX_LOOP_PHIS];
	uint32_t phi_back[MAX_LOOP_PHIS];

	/* Where this loop's entries start in the parser's carried list. */
	uint32_t carried_first;
};

/*
 * One component of a local variable or an output that a loop carries: the
 * variable, the component and the loop variable that holds it.
 */
struct drv_gpu_spirv_carried {
	uint32_t variable;
	uint32_t component;
	uint32_t value;
};

/*
 * The IR value range of a loop that has ended: [first, end) were made
 * inside it.
 */
struct drv_gpu_spirv_range {
	uint32_t first;
	uint32_t end;
};

/*
 * One index known only at run time a pointer was stepped by: the IR
 * integer of the index, the bytes (in a block), the scalars (a local) or the
 * interface slots (an input or an output) between two parts, how many parts
 * there are, and the step before it.
 */
struct drv_gpu_spirv_step {
	uint32_t index;
	uint32_t stride;
	uint32_t length;
	uint32_t before;	/* the number of the step before, plus one; 0 for none */
};

/*
 * The walk over every part a pointer's run-time indices may pick, the last
 * index moving fastest, folding what is read at each into the picked one.
 */
struct drv_gpu_spirv_choice {
	struct drv_gpu_spirv_step steps[MAX_STEPS];	/* the first index's first */
	uint32_t count;
	uint32_t digit[MAX_STEPS];			/* the part of each step the walk is at */
	uint32_t table[MAX_STEPS];			/* where each step's comparisons start in `is` */
	uint32_t value[MAX_STEPS];			/* what each step has picked so far */
	uint32_t *is;					/* the Boolean of each index being each number */
};

/*
 * The decode state threaded through both passes of one parse.
 *
 * It is heap-owned by drv_gpu_shader_parse() and owns the id table,
 * the edge list, the carried list and the construct and loop stacks until
 * the parse ends.
 */
struct drv_gpu_spirv_parser {
	const uint32_t *code;
	uint32_t words;
	uint32_t bound;
	struct drv_gpu_spirv_id *ids;
	struct drv_gpu_shader_ir *ir;

	/* What the parse lowers beyond the shared profile (DRV_GPU_SPIRV_FEATURE_*). */
	uint32_t features;

	/*
	 * The entries of every structure's and composite constant's member
	 * table together (drv_gpu_spirv_members_reserve()), held to the
	 * module's word count: a structure or a composite names each member in
	 * a word of its own, so a module that asks for more names members that
	 * do not exist.
	 */
	uint32_t member_entries;

	/* Instruction slots of ir->instructions. */
	uint32_t capacity;

	uint32_t body_instructions;

	/*
	 * The edges the OpSwitch instructions of the body can add beyond two
	 * each, to size the edge list.
	 */
	uint32_t switch_edges;

	/*
	 * A failure latched by an emitter that has no return value to carry it.
	 */
	int error;

	struct drv_gpu_compile_diagnostic diag;

	/*
	 * The block being lowered: its label (0 before the first), the IR
	 * Boolean of the channels that run it (or PREDICATE_ALWAYS), and
	 * whether its terminator has been seen.
	 */
	uint32_t block;
	uint32_t predicate;
	int terminated;

	/*
	 * Nonzero while the block is the merge block of a loop, where no phi is
	 * lowered.
	 */
	int loop_merge_block;

	/*
	 * The block now lowered is a skippable region: a
	 * SKIP_BEGIN on its predicate was emitted at its label and its SKIP_END
	 * comes before its terminator; `skip_first_value` is the first value
	 * made inside it.
	 */
	int skip_open;
	uint32_t skip_first_value;

	/*
	 * The merge block an OpSelectionMerge named for the terminator after
	 * it, or NO_VALUE.
	 */
	uint32_t pending_merge;

	/* Every edge so far, with room for two per body instruction. */
	struct drv_gpu_spirv_edge *edges;
	uint32_t edge_count;
	uint32_t edge_capacity;

	/*
	 * The selection and loop constructs the walk is inside, innermost last.
	 */
	struct drv_gpu_spirv_construct constructs[MAX_CONSTRUCT_DEPTH];
	uint32_t depth;

	/* The loops the walk is inside, innermost last. */
	struct drv_gpu_spirv_loop loops[MAX_LOOP_DEPTH];
	uint32_t loop_depth;

	/* The components the open loops carry, the outer loops' first. */
	struct drv_gpu_spirv_carried *carried;
	uint32_t carried_count;
	uint32_t carried_capacity;

	/*
	 * The value ranges of the loops that have ended, in order and apart (a
	 * loop's range takes in those of the loops that ended inside it).
	 */
	struct drv_gpu_spirv_range *closed;
	uint32_t closed_count;
	uint32_t closed_capacity;

	/*
	 * The shared constants the lowering introduces: 0.0, 1.0 and true, and
	 * the integers 16 and 0xFFFF of a 16-bit value's extension; NO_VALUE
	 * until first needed.
	 */
	uint32_t zero_value;
	uint32_t one_value;
	uint32_t true_value;
	uint32_t int_16_value;
	uint32_t int_ffff_value;

	/*
	 * What the local variables and the outputs currently hold, one IR value
	 * (or NO_VALUE, nothing stored) to a slot; each variable owns a run of
	 * it from its declaration to the end of the parse.
	 */
	uint32_t *slots;
	uint32_t slot_count;
	uint32_t slot_capacity;

	/*
	 * The indices known only at run time pointers were stepped by, one
	 * entry to each step; a pointer names its last one and each names the
	 * one before it, to the end of the parse.
	 */
	struct drv_gpu_spirv_step *steps;
	uint32_t step_count;
	uint32_t step_capacity;

	/*
	 * The entries the interface lists (ir->inputs, ir->outputs) have room
	 * for, and the uniform list (ir->uniforms).
	 */
	uint32_t io_capacity;
	uint32_t uniform_capacity;

	/*
	 * Nonzero while one element of an array of descriptors indexed at run
	 * time is lowered (spirv-descriptor.inc): a storage buffer's load is
	 * then read only for the channels whose index names the element, in
	 * every stage.
	 */
	int descriptor_select;

	/*
	 * Compute: the constants a LocalSizeId execution mode names, resolved
	 * after the declarations when local_size_by_id is nonzero, and the
	 * index plus one of the system storage buffer in the uniform list, zero
	 * until gl_NumWorkGroups is read (spirv-compute.inc).
	 */
	uint32_t local_size_id[3];
	int local_size_by_id;
	uint32_t system_uniform;

	/*
	 * Compute: nonzero once an OpReturn was lowered, after
	 * which a workgroup barrier is refused (a thread whose channels all
	 * returned would not wait at it the same number of times).
	 */
	int returned;

	/*
	 * Compute: nonzero once a workgroup barrier was lowered in a loop some
	 * channel might not enter, which drv_gpu_spirv_check_barriers() then
	 * has to accept or refuse.
	 */
	int nested_barrier;

	/*
	 * Nonzero once a variable or a block member is decorated Invariant
	 * (GLSL's invariant): every instruction of the shader is then kept
	 * apart from contraction, so an output is computed by the same
	 * operations, rounded the same way, in every program that computes it
	 * from the same expression and inputs.
	 */
	int invariant;
};

/*
 * The module of a fragment shader that does nothing (spirv.h): the Shader
 * capability, the logical GLSL450 memory model, and a void main() of the
 * upper left origin that returns.
 */
const uint32_t drv_gpu_shader_empty_fragment[DRV_GPU_SHADER_EMPTY_FRAGMENT_WORDS] = {
	0x07230203U, 0x00010000U, 0U, 5U, 0U,		/* SPIR-V 1.0, ids below 5 */
	0x00020011U, 1U,				/* OpCapability Shader */
	0x0003000eU, 0U, 1U,				/* OpMemoryModel Logical GLSL450 */
	0x0005000fU, 4U, 1U, 0x6e69616dU, 0U,		/* OpEntryPoint Fragment %1 "main" */
	0x00030010U, 1U, 7U,				/* OpExecutionMode %1 OriginUpperLeft */
	0x00020013U, 2U,				/* %2 = OpTypeVoid */
	0x00030021U, 3U, 2U,				/* %3 = OpTypeFunction %2 */
	0x00050036U, 2U, 1U, 0U, 3U,			/* %1 = OpFunction %2 None %3 */
	0x000200f8U, 4U,				/* %4 = OpLabel */
	0x000100fdU,					/* OpReturn */
	0x00010038U					/* OpFunctionEnd */
};

static int drv_gpu_spirv_parse_module(const uint32_t *words, size_t word_count, enum drv_gpu_shader_stage stage, uint32_t features, struct drv_gpu_shader_ir **out, struct drv_gpu_compile_diagnostic *diagnostic);
static int drv_gpu_spirv_inline(const uint32_t *words, size_t word_count, uint32_t **out, size_t *out_count, struct drv_gpu_compile_diagnostic *diagnostic);
static int drv_gpu_spirv_parse_lowered(const uint32_t *words, size_t word_count, enum drv_gpu_shader_stage stage, uint32_t features, struct drv_gpu_shader_ir **out, struct drv_gpu_compile_diagnostic *diagnostic);
static int drv_gpu_spirv_parse_inputs(const uint32_t *words, size_t word_count, enum drv_gpu_shader_stage stage, uint32_t features, struct drv_gpu_shader_ir **out, struct drv_gpu_compile_diagnostic *diagnostic);
static int drv_gpu_spirv_pass_declarations(struct drv_gpu_spirv_parser *parser);
static int drv_gpu_spirv_declare(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_declare_entry_point(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_declare_decoration(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_declare_member_decoration(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_declare_type(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static struct drv_gpu_spirv_id *drv_gpu_spirv_declared_type(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static struct drv_gpu_spirv_id *drv_gpu_spirv_member_type(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static int drv_gpu_spirv_declare_constant(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_declare_constant_bool(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode);
static int drv_gpu_spirv_declare_undef(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_declare_constant_null(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_null_scalars(struct drv_gpu_spirv_parser *parser, uint32_t type_id, uint32_t *scalars, uint32_t capacity, uint32_t *filled, uint32_t depth);
static int drv_gpu_spirv_declare_constant_composite(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_constituent_fits(struct drv_gpu_spirv_parser *parser, uint32_t constituent_type, uint32_t part_type);
static int drv_gpu_spirv_declare_variable(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_decoration_ignored(uint32_t decoration);
static int drv_gpu_spirv_add_io(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t type_id, int is_input, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_add_io_run(struct drv_gpu_spirv_parser *parser, int is_input, uint32_t location, uint32_t count, uint32_t components, uint32_t flat, uint32_t noperspective, uint32_t centroid);
static int drv_gpu_spirv_add_uniform(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t kind);
static int drv_gpu_spirv_find_tables(struct drv_gpu_spirv_parser *parser);
static void drv_gpu_spirv_table_use(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t *root, uint32_t *stored);
static int drv_gpu_spirv_table_literal(uint32_t opcode);
static int drv_gpu_spirv_pass_body(struct drv_gpu_spirv_parser *parser);
static int drv_gpu_spirv_lower(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static void drv_gpu_spirv_mark_no_contraction(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t first);
static int drv_gpu_spirv_lower_variable(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_declare_private(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_access_chain(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_chain_block(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, struct drv_gpu_spirv_id *pointee, struct drv_gpu_spirv_id *index_record, uint32_t index_id, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_offset_add(uint32_t *byte_offset, uint64_t step);
static int drv_gpu_spirv_index_scalar(struct drv_gpu_spirv_parser *parser, uint32_t index_id, uint32_t *index, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_step_list(const struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *pointer, struct drv_gpu_spirv_step *steps);
static int drv_gpu_spirv_storage_step(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, uint32_t index_id, uint32_t stride, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_step_add(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, uint32_t index_id, uint32_t stride, uint32_t length, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_choice_open(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *pointer, struct drv_gpu_spirv_choice *choice, int zero, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_choice_place(const struct drv_gpu_spirv_choice *choice);
static int drv_gpu_spirv_choice_take(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_choice *choice, uint32_t value);
static uint32_t drv_gpu_spirv_choice_hit(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_choice *choice);
static int drv_gpu_spirv_choice_next(struct drv_gpu_spirv_choice *choice);
static void drv_gpu_spirv_choice_close(struct drv_gpu_spirv_choice *choice);
static int drv_gpu_spirv_block_place(const struct drv_gpu_spirv_id *pointer, uint32_t columns, uint32_t column_index, uint32_t row, uint32_t *place);
static int drv_gpu_spirv_chain_scalars(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, struct drv_gpu_spirv_id *pointee, struct drv_gpu_spirv_id *index_record, uint32_t index_id, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_chain_dynamic(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, struct drv_gpu_spirv_id *pointee, uint32_t index_id, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_load(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_load_local(struct drv_gpu_spirv_parser *parser, const uint32_t *word, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, uint32_t components, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_load_table(struct drv_gpu_spirv_parser *parser, const uint32_t *word, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, const struct drv_gpu_spirv_step *step, uint32_t components, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_table_scalar(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *variable, uint32_t index);
static int drv_gpu_spirv_lower_load_output(struct drv_gpu_spirv_parser *parser, const uint32_t *word, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, uint32_t components, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_load_input(struct drv_gpu_spirv_parser *parser, const uint32_t *word, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, uint32_t components, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_local_scalar(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *variable, uint32_t index);
static int drv_gpu_spirv_input_flat(struct drv_gpu_spirv_parser *parser, uint32_t location);
static uint32_t drv_gpu_spirv_index_is(struct drv_gpu_spirv_parser *parser, uint32_t index, uint32_t number);
static int drv_gpu_spirv_lower_load_block(struct drv_gpu_spirv_parser *parser, const uint32_t *word, struct drv_gpu_spirv_id *pointer, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_load_word(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *pointer, uint32_t byte);
static int drv_gpu_spirv_lower_store(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_storage(struct drv_gpu_spirv_parser *parser, const uint32_t *word, const struct drv_gpu_spirv_id *pointer, const uint32_t *scalars, uint32_t components, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_storage_offset(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *pointer, uint32_t byte);
static int drv_gpu_spirv_is_buffer_block(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static int drv_gpu_spirv_lower_store_local(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, const uint32_t *scalars, uint32_t components, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_store_output(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, const uint32_t *scalars, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_output_slot(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *variable, uint32_t slot_index, uint32_t value, int is_builtin, uint32_t builtin_location);
static int drv_gpu_spirv_lower_arithmetic(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_integer(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_lower_integer_component(struct drv_gpu_spirv_parser *parser, uint32_t opcode, uint32_t left, uint32_t right);
static uint32_t drv_gpu_spirv_absolute_integer(struct drv_gpu_spirv_parser *parser, uint32_t value, uint32_t negative);
static int drv_gpu_spirv_lower_integer_unary(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_convert(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_width_convert(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_bitcast(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_float_remainder(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_vector_times_scalar(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_matrix_product(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_transpose(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_outer_product(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_negate(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_dot(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_dot_value(struct drv_gpu_spirv_parser *parser, const uint32_t *left, const uint32_t *right, uint32_t components);
static int drv_gpu_spirv_lower_construct(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_extract(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_insert(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_copy(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_composite_part(struct drv_gpu_spirv_parser *parser, uint32_t type_id, const uint32_t *word, uint32_t count, uint32_t first_index, uint32_t *first, uint32_t *length, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_shuffle(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_extended(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_lower_extended_component(struct drv_gpu_spirv_parser *parser, uint32_t function, uint32_t operand[3][4], uint32_t component);
static uint32_t drv_gpu_spirv_smooth_step(struct drv_gpu_spirv_parser *parser, uint32_t edge0, uint32_t edge1, uint32_t x);
static int drv_gpu_spirv_lower_matrix_function(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_minor_determinant(struct drv_gpu_spirv_parser *parser, const uint32_t *matrix, uint32_t rows, const uint32_t *columns_kept, const uint32_t *rows_kept, uint32_t size);
static int drv_gpu_spirv_lower_half(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_geometric(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_divide(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_compare(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_lower_compare_component(struct drv_gpu_spirv_parser *parser, uint32_t opcode, uint32_t left, uint32_t right);
static int drv_gpu_spirv_lower_integer_compare(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_logical(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_any_all(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_select(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_sample(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_derivative(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_texel_offset(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t *bits, uint32_t opcode, uint32_t offset);
static struct drv_gpu_spirv_id * drv_gpu_spirv_image_type(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *image);
static void drv_gpu_spirv_texture_param(uint32_t *params, uint32_t *count, uint32_t value);
static uint32_t drv_gpu_spirv_image_shape(const struct drv_gpu_spirv_id *type);
static int drv_gpu_spirv_emit_texture(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *image, uint32_t image_shape, const uint32_t *params, uint32_t param_count, uint32_t message, uint32_t texel_offset, uint32_t *first);
static int drv_gpu_spirv_lower_image(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_texture(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_gather(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_fetch(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_query(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_label(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_find_loop_merge(struct drv_gpu_spirv_parser *parser, uint32_t offset, uint32_t *merge, uint32_t *continue_target);
static int drv_gpu_spirv_loop_open(struct drv_gpu_spirv_parser *parser, uint32_t header, uint32_t merge, uint32_t continue_target, uint32_t *predicate, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_loop_stores(struct drv_gpu_spirv_parser *parser, uint32_t offset, uint32_t merge, uint32_t **marks);
static int drv_gpu_spirv_loop_own(struct drv_gpu_spirv_parser *parser, uint32_t header, uint32_t merge, uint32_t continue_target, uint32_t *marks);
static void drv_gpu_spirv_loop_use(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, int plain, uint32_t *root, uint32_t *state);
static uint32_t drv_gpu_spirv_loop_variable(struct drv_gpu_spirv_parser *parser, const uint32_t *marks, uint32_t id);
static void drv_gpu_spirv_loop_begin(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_loop *loop);
static int drv_gpu_spirv_lower_loop_merge(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_loop_back_edge(struct drv_gpu_spirv_parser *parser, uint32_t predicate, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_loop_close(struct drv_gpu_spirv_parser *parser, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_carry(struct drv_gpu_spirv_parser *parser, uint32_t variable, uint32_t component, uint32_t value);
static int drv_gpu_spirv_lower_phi(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_header_phi(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_loop *loop, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_branch(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_branch_conditional(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_switch(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_kill(struct drv_gpu_spirv_parser *parser, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_return(struct drv_gpu_spirv_parser *parser, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_edge_add(struct drv_gpu_spirv_parser *parser, uint32_t target, uint32_t predicate, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_edge_predicate(struct drv_gpu_spirv_parser *parser, uint32_t from, uint32_t to, int *found);
static uint32_t drv_gpu_spirv_predicate_and(struct drv_gpu_spirv_parser *parser, uint32_t predicate, uint32_t condition);
static uint32_t drv_gpu_spirv_predicated_value(struct drv_gpu_spirv_parser *parser, uint32_t value, uint32_t previous);
static uint32_t drv_gpu_spirv_shared_constant(struct drv_gpu_spirv_parser *parser, uint32_t *slot, enum drv_gpu_shader_ir_op op, uint32_t bits);
static uint32_t drv_gpu_spirv_float_constant(struct drv_gpu_spirv_parser *parser, uint32_t bits);
static uint32_t drv_gpu_spirv_integer_constant(struct drv_gpu_spirv_parser *parser, uint32_t bits);
static void drv_gpu_spirv_load_block_indirect(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *pointer, struct drv_gpu_spirv_id *record, uint32_t columns, uint32_t rows);
static uint32_t drv_gpu_spirv_select_value(struct drv_gpu_spirv_parser *parser, uint32_t condition, uint32_t taken, uint32_t other);
static void drv_gpu_spirv_guard(struct drv_gpu_spirv_parser *parser, struct drv_gpu_shader_ir_inst *inst);
static void drv_gpu_spirv_skip_open(struct drv_gpu_spirv_parser *parser);
static void drv_gpu_spirv_skip_close(struct drv_gpu_spirv_parser *parser);
static uint32_t drv_gpu_spirv_move_value(struct drv_gpu_spirv_parser *parser, uint32_t destination, uint32_t source);
static int drv_gpu_spirv_refuse(struct drv_gpu_spirv_parser *parser, uint32_t opcode, uint32_t word_offset, const char *reason);
static struct drv_gpu_spirv_id * drv_gpu_spirv_id(struct drv_gpu_spirv_parser *parser, uint32_t id);
static uint32_t drv_gpu_spirv_kind_components(struct drv_gpu_spirv_parser *parser, uint32_t type_id, uint32_t scalar);
static uint32_t drv_gpu_spirv_float_components(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static uint32_t drv_gpu_spirv_int_components(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static uint32_t drv_gpu_spirv_bool_components(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static uint32_t drv_gpu_spirv_value_components(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static int drv_gpu_spirv_type_has_int16(struct drv_gpu_spirv_parser *parser, uint32_t type_id, uint32_t depth);
static int drv_gpu_spirv_type_int16_anywhere(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *type);
static uint32_t drv_gpu_spirv_int_width(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static uint32_t drv_gpu_spirv_operand_int_width(struct drv_gpu_spirv_parser *parser, uint32_t id);
static uint32_t drv_gpu_spirv_extend16(struct drv_gpu_spirv_parser *parser, uint32_t value, uint32_t width, int is_signed);
static uint32_t drv_gpu_spirv_matrix_components(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static uint32_t drv_gpu_spirv_float_components_wide(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static int drv_gpu_spirv_type_size(struct drv_gpu_spirv_parser *parser, uint32_t type_id, uint32_t depth, uint32_t *scalars, uint32_t *locations);
static int drv_gpu_spirv_type_measure(struct drv_gpu_spirv_parser *parser, uint32_t type_id, uint32_t *scalars, uint32_t *locations);
static uint32_t drv_gpu_spirv_aggregate_scalars(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static int drv_gpu_spirv_type_step(struct drv_gpu_spirv_parser *parser, uint32_t type_id, uint32_t index, uint32_t *next_type, uint32_t *scalar_offset, uint32_t *io_offset, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_io_map(struct drv_gpu_spirv_parser *parser, uint32_t type_id, uint32_t depth, uint32_t base, uint32_t *map, uint32_t *count, uint32_t capacity);
static int drv_gpu_spirv_variable_slots(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *variable, uint32_t count);
static uint32_t *
drv_gpu_spirv_variable_slot(struct drv_gpu_spirv_parser *parser,
			    const struct drv_gpu_spirv_id *variable,
			    uint32_t index);
static uint32_t drv_gpu_spirv_operand_type(struct drv_gpu_spirv_parser *parser, uint32_t id);
static uint32_t drv_gpu_spirv_operand_int_components(struct drv_gpu_spirv_parser *parser, uint32_t id);
static uint32_t drv_gpu_spirv_operand_float_components(struct drv_gpu_spirv_parser *parser, uint32_t id);
static void drv_gpu_spirv_operand_shape(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t *columns, uint32_t *rows);
static uint32_t drv_gpu_spirv_emit_value(struct drv_gpu_spirv_parser *parser, enum drv_gpu_shader_ir_op op, uint32_t source0, uint32_t source1);
static struct drv_gpu_shader_ir_inst * drv_gpu_spirv_emit(struct drv_gpu_spirv_parser *parser, enum drv_gpu_shader_ir_op op, uint32_t dst, uint32_t source0, uint32_t source1);
static uint32_t drv_gpu_spirv_new_value(struct drv_gpu_spirv_parser *parser);
static uint32_t drv_gpu_spirv_operand(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t comp[4]);
static uint32_t drv_gpu_spirv_operand_wide(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t comp[MAX_COMPONENTS]);
static uint32_t drv_gpu_spirv_operand_scalars(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t *comp, uint32_t capacity);
static uint32_t drv_gpu_spirv_operand_scalars_at(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t *comp, uint32_t capacity, uint32_t depth);
static uint32_t *drv_gpu_spirv_value_scalars(struct drv_gpu_spirv_id *record);
static uint32_t drv_gpu_spirv_operand_aggregate(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t small[MAX_COMPONENTS], uint32_t **scalars, uint32_t **table);
static int drv_gpu_spirv_insert_part(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, const uint32_t *object, uint32_t object_count, const uint32_t *composite, uint32_t composite_count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_is_wide_value(struct drv_gpu_spirv_parser *parser, uint32_t id);
static int drv_gpu_spirv_store_wide_local(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, uint32_t value, uint32_t components, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_extract_part(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, const uint32_t *composite, uint32_t composite_count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_escaped(struct drv_gpu_spirv_parser *parser, uint32_t value);
static int drv_gpu_spirv_grow_closed(struct drv_gpu_spirv_parser *parser);
static uint32_t drv_gpu_spirv_constant_operand(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, uint32_t comp[MAX_COMPONENTS]);
static struct drv_gpu_spirv_id * drv_gpu_spirv_result(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t type_id, uint32_t count, int fresh);
static struct drv_gpu_spirv_id * drv_gpu_spirv_result_wide(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t type_id, uint32_t count, int fresh);
static int drv_gpu_spirv_declare_execution_mode(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_compute_declared(struct drv_gpu_spirv_parser *parser);
static int drv_gpu_spirv_declare_system(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_chain_system(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, struct drv_gpu_spirv_id *pointee, struct drv_gpu_spirv_id *index_record, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_load_system(struct drv_gpu_spirv_parser *parser, const uint32_t *word, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, uint32_t components, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_system_component(struct drv_gpu_spirv_parser *parser, uint32_t builtin, uint32_t component);
static uint32_t drv_gpu_spirv_load_system(struct drv_gpu_spirv_parser *parser, uint32_t which);
static uint32_t drv_gpu_spirv_system_uniform(struct drv_gpu_spirv_parser *parser);
static int drv_gpu_spirv_lower_atomic(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_atomic_access(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_atomic_pointer(struct drv_gpu_spirv_parser *parser, uint32_t pointer_id, struct drv_gpu_spirv_id **pointer, struct drv_gpu_spirv_id **variable, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_array_length(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static const char *drv_gpu_spirv_compute_refusal(uint32_t opcode);
static int drv_gpu_spirv_declare_shared(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_shared_bytes(struct drv_gpu_spirv_parser *parser, uint32_t type_id);
static uint32_t drv_gpu_spirv_shared_bytes_of(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *type);
static int drv_gpu_spirv_chain_shared(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, struct drv_gpu_spirv_id *pointee, struct drv_gpu_spirv_id *index_record, uint32_t index_id, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_shared(struct drv_gpu_spirv_parser *parser, const uint32_t *word, const struct drv_gpu_spirv_id *pointer, const uint32_t *scalars, uint32_t components, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_round_shared_bytes(uint32_t bytes, const struct drv_gpu_shader_shared_memory *memory);
static int drv_gpu_spirv_shared_is_access(const struct drv_gpu_shader_ir_inst *inst);
static int drv_gpu_spirv_shared_needs_mask(const struct drv_gpu_shader_ir_inst *inst, const uint8_t *safe_const, uint32_t value_count);
static void drv_gpu_spirv_scan_shared(const struct drv_gpu_shader_ir *ir, uint32_t rounded_bytes, int contain, uint8_t *safe_const, int *reads, uint32_t *and_count);
static void drv_gpu_spirv_write_clear_shared(struct drv_gpu_shader_ir_inst *out, uint32_t *cursor, uint32_t *next_value, uint32_t stride, uint32_t rounded_bytes);
static void drv_gpu_spirv_copy_shared_body(const struct drv_gpu_shader_ir *ir, int contain, const uint8_t *safe_const, uint32_t mask_value, struct drv_gpu_shader_ir_inst *out, uint32_t *cursor, uint32_t *next_value);
static int drv_gpu_spirv_semantics(struct drv_gpu_spirv_parser *parser, uint32_t semantics_id, uint32_t *fences, uint32_t opcode, uint32_t offset);
static void drv_gpu_spirv_fence(struct drv_gpu_spirv_parser *parser, uint32_t fences);
static int drv_gpu_spirv_lower_barrier(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_elect(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_uniform_sources(const struct drv_gpu_shader_ir_inst *inst);
static int drv_gpu_spirv_spread_varying(struct drv_gpu_spirv_parser *parser, uint8_t *varying, int *changed);
static int drv_gpu_spirv_check_barriers(struct drv_gpu_spirv_parser *parser);
static int drv_gpu_spirv_invocation_scope(struct drv_gpu_spirv_parser *parser, uint32_t scope_id);
static int drv_gpu_spirv_group_scope(struct drv_gpu_spirv_parser *parser, uint32_t scope_id, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_group_same(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t value_id, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_group_constant(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t bits);
static int drv_gpu_spirv_lower_group(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_ballot(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_ballot_read(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_ballot_bit(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_group_arithmetic(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_group_identity(struct drv_gpu_spirv_parser *parser, uint32_t opcode, uint32_t type_id, uint32_t *bits);
static int drv_gpu_spirv_subgroup_builtin(uint32_t builtin);
static int drv_gpu_spirv_declare_view_index(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_group_component(struct drv_gpu_spirv_parser *parser, uint32_t component);
static int drv_gpu_spirv_geometry_mode(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_geometry_declared(struct drv_gpu_spirv_parser *parser);
static int drv_gpu_spirv_declare_geometry_input(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_chain_vertex(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, struct drv_gpu_spirv_id *pointee, struct drv_gpu_spirv_id *index_record, uint32_t index_id, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_load_vertex(struct drv_gpu_spirv_parser *parser, const uint32_t *word, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, uint32_t components, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_gl_in_location(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, uint32_t slot, uint32_t *location, uint32_t *component, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_geometry_output(struct drv_gpu_spirv_parser *parser, uint32_t builtin, uint32_t *location, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_emit(struct drv_gpu_spirv_parser *parser, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_storage_format(uint32_t image_format);
static int drv_gpu_spirv_add_constant_uniform(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_add_buffer_uniform(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t kind, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_add_sampler_array(struct drv_gpu_spirv_parser *parser, uint32_t id, const struct drv_gpu_spirv_id *type, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_is_image_array(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *type);
static int drv_gpu_spirv_add_image_array(struct drv_gpu_spirv_parser *parser, uint32_t id, const struct drv_gpu_spirv_id *type, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_add_descriptor_array(struct drv_gpu_spirv_parser *parser, uint32_t id, const struct drv_gpu_spirv_id *type, uint32_t kind, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_chain_descriptor(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, const struct drv_gpu_spirv_id *pointee, const struct drv_gpu_spirv_id *index_record, uint32_t index_id, uint32_t opcode, uint32_t offset);
static void drv_gpu_spirv_descriptor_copy(struct drv_gpu_spirv_id *record, const struct drv_gpu_spirv_id *source);
static uint32_t drv_gpu_spirv_descriptor_operand(uint32_t opcode, uint32_t count);
static int drv_gpu_spirv_lower_elements(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_query_lod(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_image_uniform(struct drv_gpu_spirv_parser *parser, uint32_t set, uint32_t binding, uint32_t format);
static uint32_t drv_gpu_spirv_resource_image_uniform(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *image, const struct drv_gpu_spirv_id *type);
static uint32_t drv_gpu_spirv_consecutive(struct drv_gpu_spirv_parser *parser, const uint32_t *values, uint32_t count);
static int drv_gpu_spirv_image_params(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *type, uint32_t coordinate_id, const uint32_t *word, uint32_t count, uint32_t operands, uint32_t *params, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_image_read(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_image_write(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_query_samples(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_texel_pointer(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_members_reserve(struct drv_gpu_spirv_parser *parser, struct drv_gpu_spirv_id *record, uint32_t count);
static const struct drv_gpu_spirv_member *drv_gpu_spirv_member_of(const struct drv_gpu_spirv_id *record, uint32_t index);
static void drv_gpu_spirv_free_ids(struct drv_gpu_spirv_parser *parser);
static void drv_gpu_spirv_mark_invariant(struct drv_gpu_spirv_parser *parser);
static int drv_gpu_spirv_store_constant_local(struct drv_gpu_spirv_parser *parser, const struct drv_gpu_spirv_id *pointer, const struct drv_gpu_spirv_id *variable, uint32_t constant, uint32_t components, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_flatten_constant(struct drv_gpu_spirv_parser *parser, uint32_t id, uint32_t *scalars, uint32_t capacity, uint32_t *filled, uint32_t depth);
static int drv_gpu_spirv_lower_math(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_math_component(struct drv_gpu_spirv_parser *parser, uint32_t function, uint32_t operand[3][4], uint32_t component);
static uint32_t drv_gpu_spirv_math_integer_op(struct drv_gpu_spirv_parser *parser, enum drv_gpu_shader_ir_op op, uint32_t value, uint32_t bits);
static uint32_t drv_gpu_spirv_math_float_op(struct drv_gpu_spirv_parser *parser, enum drv_gpu_shader_ir_op op, uint32_t value, uint32_t bits);
static uint32_t drv_gpu_spirv_math_with_sign(struct drv_gpu_spirv_parser *parser, uint32_t magnitude, uint32_t sign_source);
static uint32_t drv_gpu_spirv_math_is_nan(struct drv_gpu_spirv_parser *parser, uint32_t x);
static uint32_t drv_gpu_spirv_math_is_infinity(struct drv_gpu_spirv_parser *parser, uint32_t x);
static uint32_t drv_gpu_spirv_math_polynomial(struct drv_gpu_spirv_parser *parser, uint32_t x, const uint32_t *coefficients, uint32_t count);
static uint32_t drv_gpu_spirv_math_atan_unit(struct drv_gpu_spirv_parser *parser, uint32_t t);
static uint32_t drv_gpu_spirv_math_atan(struct drv_gpu_spirv_parser *parser, uint32_t x);
static uint32_t drv_gpu_spirv_math_atan2(struct drv_gpu_spirv_parser *parser, uint32_t y, uint32_t x);
static uint32_t drv_gpu_spirv_math_exp_pair(struct drv_gpu_spirv_parser *parser, uint32_t x, uint32_t *negative);
static uint32_t drv_gpu_spirv_math_log(struct drv_gpu_spirv_parser *parser, uint32_t x);
static uint32_t drv_gpu_spirv_math_hyperbolic(struct drv_gpu_spirv_parser *parser, uint32_t function, uint32_t x);
static uint32_t drv_gpu_spirv_math_inverse_hyperbolic(struct drv_gpu_spirv_parser *parser, uint32_t function, uint32_t x);
static uint32_t drv_gpu_spirv_math_ldexp(struct drv_gpu_spirv_parser *parser, uint32_t x, uint32_t exponent);
static uint32_t drv_gpu_spirv_math_signed_clamp(struct drv_gpu_spirv_parser *parser, uint32_t value, uint32_t low, uint32_t high);
static uint32_t drv_gpu_spirv_math_nan_min_max(struct drv_gpu_spirv_parser *parser, uint32_t function, uint32_t x, uint32_t y);
static uint32_t drv_gpu_spirv_math_find_lsb(struct drv_gpu_spirv_parser *parser, uint32_t x);
static uint32_t drv_gpu_spirv_math_find_msb(struct drv_gpu_spirv_parser *parser, uint32_t x);
static uint32_t drv_gpu_spirv_math_power_number(struct drv_gpu_spirv_parser *parser, uint32_t power);
static void drv_gpu_spirv_math_frexp(struct drv_gpu_spirv_parser *parser, uint32_t x, uint32_t *significand, uint32_t *exponent);
static int drv_gpu_spirv_lower_split(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_pack(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_math_pack_norm(struct drv_gpu_spirv_parser *parser, uint32_t function, const uint32_t *operand);
static uint32_t drv_gpu_spirv_math_unpack_norm(struct drv_gpu_spirv_parser *parser, uint32_t function, uint32_t packed, uint32_t index);
static int drv_gpu_spirv_lower_facing(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static int drv_gpu_spirv_lower_float_class(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_math_low_mask(struct drv_gpu_spirv_parser *parser, uint32_t count);
static int drv_gpu_spirv_lower_bit_field(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_math_bit_reverse(struct drv_gpu_spirv_parser *parser, uint32_t x);
static uint32_t drv_gpu_spirv_math_bit_count(struct drv_gpu_spirv_parser *parser, uint32_t x);
static int drv_gpu_spirv_lower_bit_unary(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);
static uint32_t drv_gpu_spirv_math_multiply_high(struct drv_gpu_spirv_parser *parser, uint32_t a, uint32_t b, int is_signed);
static int drv_gpu_spirv_lower_extended_integer(struct drv_gpu_spirv_parser *parser, const uint32_t *word, uint32_t count, uint32_t opcode, uint32_t offset);

/*
 * Parses SPIR-V words into the scalar IR of one stage.
 *
 * Returns 0 and the IR in `*out`, EINVAL for a malformed module, ENOTSUP for
 * valid SPIR-V this parser does not lower, or ENOMEM.  On a failure `*out` is
 * NULL and, when `diagnostic` is not NULL, it names the refused instruction
 * (it is cleared on entry and stays clear for a failure that names none).
 */
int
drv_gpu_shader_parse(
	const uint32_t *words,
	size_t word_count,
	enum drv_gpu_shader_stage stage,
	struct drv_gpu_shader_ir **out,
	struct drv_gpu_compile_diagnostic *diagnostic)
{
	int error;

	/* The profile every backend shares, without the features. */
	error = drv_gpu_shader_parse_features(words,
					      word_count,
					      stage,
					      0U,
					      out,
					      diagnostic);
	if (error != 0)
		return error;

	/* Succeeded: the IR is the caller's. */
	return 0;
}

/*
 * Parses SPIR-V words into the scalar IR of one stage, lowering what the
 * bits of `features` (DRV_GPU_SPIRV_FEATURE_*) add.
 *
 * Returns as drv_gpu_shader_parse().
 */
int
drv_gpu_shader_parse_features(
	const uint32_t *words,
	size_t word_count,
	enum drv_gpu_shader_stage stage,
	uint32_t features,
	struct drv_gpu_shader_ir **out,
	struct drv_gpu_compile_diagnostic *diagnostic)
{
	int error;
	uint32_t *inlined;
	size_t inlined_count;

	/* A backend that reads input attachments as images has them rewritten first. */
	if ((features & DRV_GPU_SPIRV_FEATURE_LOWER_INPUT_ATTACHMENTS) != 0U) {
		error = drv_gpu_spirv_parse_inputs(words,
						   word_count,
						   stage,
						   features,
						   out,
						   diagnostic);
		if (error != 0)
			return error;

		/* Succeeded: the IR is the caller's. */
		return 0;
	}

	/* A backend without image instructions has its storage images lowered first. */
	if ((features & DRV_GPU_SPIRV_FEATURE_LOWER_STORAGE_IMAGES) != 0U) {
		error = drv_gpu_spirv_parse_lowered(words,
						    word_count,
						    stage,
						    features,
						    out,
						    diagnostic);
		if (error != 0)
			return error;

		/* Succeeded: the IR is the caller's. */
		return 0;
	}

	/* Without the inlining feature the module is parsed as it is. */
	if ((features & DRV_GPU_SPIRV_FEATURE_INLINE_CALLS) == 0U) {
		error = drv_gpu_spirv_parse_module(words,
						   word_count,
						   stage,
						   features,
						   out,
						   diagnostic);
		if (error != 0)
			return error;

		/* Succeeded: the IR is the caller's. */
		return 0;
	}

	/* Every call starts without a previous module refusal. */
	if (diagnostic != NULL)
		kern_memset(diagnostic, 0, sizeof(*diagnostic));
	if (out == NULL)
		return EINVAL;
	*out = NULL;

	/* Rewrites a module of several functions with the calls inlined. */
	error = drv_gpu_spirv_inline(words,
				     word_count,
				     &inlined,
				     &inlined_count,
				     diagnostic);
	if (error != 0)
		return error;

	/* A module of one function is parsed as it is, a rewritten one as rewritten. */
	if (inlined == NULL) {
		error = drv_gpu_spirv_parse_module(words,
						   word_count,
						   stage,
						   features,
						   out,
						   diagnostic);
	} else {
		error = drv_gpu_spirv_parse_module(inlined,
						   inlined_count,
						   stage,
						   features,
						   out,
						   diagnostic);
		kern_free(inlined);
	}
	if (error != 0)
		return error;

	/* Succeeded: the IR is the caller's. */
	return 0;
}

/*
 * Parses a module whose input attachments are rewritten as sampled images
 * first (drv_gpu_spirv_lower_input_attachments), with the other features;
 * a module without one is parsed as it is.
 */
static int
drv_gpu_spirv_parse_inputs(
	const uint32_t *words,
	size_t word_count,
	enum drv_gpu_shader_stage stage,
	uint32_t features,
	struct drv_gpu_shader_ir **out,
	struct drv_gpu_compile_diagnostic *diagnostic)
{
	uint32_t *lowered;
	size_t lowered_count;
	uint32_t rest;
	int error;

	/* Rewrites the input attachments. */
	error = drv_gpu_spirv_lower_input_attachments_unsigned(words,
							       word_count,
							       (features & DRV_GPU_SPIRV_FEATURE_LOWER_INPUT_UNSIGNED) != 0U,
							       &lowered,
							       &lowered_count,
							       diagnostic);
	if (error != 0)
		return error;

	/* Parses the module as rewritten, or as it is, with the rest of the features. */
	rest = features & ~(DRV_GPU_SPIRV_FEATURE_LOWER_INPUT_ATTACHMENTS | DRV_GPU_SPIRV_FEATURE_LOWER_INPUT_UNSIGNED);
	if (lowered == NULL) {
		error = drv_gpu_shader_parse_features(words, word_count, stage, rest, out, diagnostic);
	} else {
		error = drv_gpu_shader_parse_features(lowered, lowered_count, stage, rest, out, diagnostic);
		kern_free(lowered);
	}
	if (error != 0)
		return error;

	/* Succeeded: the IR is the caller's. */
	return 0;
}

/*
 * Parses a module whose storage images are lowered to buffers first: a
 * module without one is parsed with the other features as it is; a
 * lowered one has the lowering's functions (and any of its own) inlined,
 * then is parsed.
 */
static int
drv_gpu_spirv_parse_lowered(
	const uint32_t *words,
	size_t word_count,
	enum drv_gpu_shader_stage stage,
	uint32_t features,
	struct drv_gpu_shader_ir **out,
	struct drv_gpu_compile_diagnostic *diagnostic)
{
	int error;
	uint32_t *lowered;
	size_t lowered_count;
	uint32_t *inlined;
	size_t inlined_count;
	uint32_t rest;

	/* Every call starts without a previous module refusal. */
	if (diagnostic != NULL)
		kern_memset(diagnostic, 0, sizeof(*diagnostic));
	if (out == NULL)
		return EINVAL;
	*out = NULL;

	/* Rewrites the storage images. */
	error = drv_gpu_spirv_lower_storage_images(words,
						   word_count,
						   &lowered,
						   &lowered_count,
						   diagnostic);
	if (error != 0)
		return error;

	/* A module without one is parsed with the rest of the features. */
	rest = features & ~DRV_GPU_SPIRV_FEATURE_LOWER_STORAGE_IMAGES;
	if (lowered == NULL) {
		error = drv_gpu_shader_parse_features(words,
						      word_count,
						      stage,
						      rest,
						      out,
						      diagnostic);
		if (error != 0)
			return error;

		/* Succeeded: the IR is the caller's. */
		return 0;
	}

	/* The lowering's functions are inlined. */
	error = drv_gpu_spirv_inline(lowered,
				     lowered_count,
				     &inlined,
				     &inlined_count,
				     diagnostic);
	if (error != 0) {
		kern_free(lowered);
		return error;
	}

	/* Parses the module of one function. */
	if (inlined == NULL) {
		error = drv_gpu_spirv_parse_module(lowered,
						   lowered_count,
						   stage,
						   rest,
						   out,
						   diagnostic);
	} else {
		error = drv_gpu_spirv_parse_module(inlined,
						   inlined_count,
						   stage,
						   rest,
						   out,
						   diagnostic);
		kern_free(inlined);
	}
	kern_free(lowered);
	if (error != 0)
		return error;

	/* Succeeded: the IR is the caller's. */
	return 0;
}

/*
 * Parses one module's words into the scalar IR of one stage, lowering what
 * the bits of `features` add; the entry function is the only function.
 */
static int
drv_gpu_spirv_parse_module(
	const uint32_t *words,
	size_t word_count,
	enum drv_gpu_shader_stage stage,
	uint32_t features,
	struct drv_gpu_shader_ir **out,
	struct drv_gpu_compile_diagnostic *diagnostic)
{
	int error;
	struct drv_gpu_spirv_parser *parser;
	struct drv_gpu_shader_ir *ir;
	uint32_t slots;

	/* Every call starts without a previous module refusal. */
	if (diagnostic != NULL)
		kern_memset(diagnostic, 0, sizeof(*diagnostic));

	/* Requires a place to publish the wholly parsed shader. */
	if (out == NULL)
		return EINVAL;

	/* The caller receives nothing unless the whole module parses. */
	*out = NULL;

	/*
	 * The stage the caller expects must be one of the known ones (a module
	 * without an entry point keeps it).
	 */
	if ((uint32_t)stage >= DRV_GPU_STAGE_COUNT)
		return EINVAL;

	/*
	 * Refuses a missing stream or a length the 32-bit parser cannot
	 * represent.
	 */
	if (words == NULL || word_count > UINT32_MAX)
		return EINVAL;

	/* A module must have a header and a matching magic. */
	if (word_count < SPIRV_HEADER_WORDS)
		return EINVAL;
	if (words[0] != SPIRV_MAGIC)
		return EINVAL;

	/* The id bound sizes the id table, so it must be present and modest. */
	if (words[3] == 0U)
		return EINVAL;
	if (words[3] > SPIRV_MAX_BOUND)
		return EINVAL;

	/* Allocates the IR the parse fills. */
	ir = kern_calloc(1U, sizeof(*ir));
	if (ir == NULL)
		return ENOMEM;
	ir->stage = stage;

	/*
	 * Keeps the decode state off the finite kernel stack until this parse
	 * ends.
	 */
	parser = kern_calloc(1U, sizeof(*parser));
	if (parser == NULL) {
		kern_free(ir);
		return ENOMEM;
	}

	/* Prepares the decode state and its id table. */
	parser->code = words;
	parser->words = (uint32_t)word_count;
	parser->bound = words[3];
	parser->ir = ir;
	parser->features = features;
	parser->predicate = PREDICATE_ALWAYS;
	parser->pending_merge = NO_VALUE;
	parser->zero_value = NO_VALUE;
	parser->one_value = NO_VALUE;
	parser->true_value = NO_VALUE;
	parser->int_16_value = NO_VALUE;
	parser->int_ffff_value = NO_VALUE;
	parser->ids = kern_calloc(parser->bound, sizeof(*parser->ids));
	if (parser->ids == NULL) {
		kern_free(ir);
		kern_free(parser);
		return ENOMEM;
	}

	/*
	 * Interface lists are bounded by the id count and the locations a
	 * shader's own interface may take (an array or a block takes several).
	 */
	slots = parser->bound + MAX_USER_LOCATION;
	parser->io_capacity = slots;

	/* Allocates the input list. */
	ir->inputs = kern_calloc(slots, sizeof(*ir->inputs));
	if (ir->inputs == NULL) {
		drv_gpu_shader_ir_free(ir);
		drv_gpu_spirv_free_ids(parser);
		kern_free(parser);
		return ENOMEM;
	}

	/* Allocates the output list. */
	ir->outputs = kern_calloc(slots, sizeof(*ir->outputs));
	if (ir->outputs == NULL) {
		drv_gpu_shader_ir_free(ir);
		drv_gpu_spirv_free_ids(parser);
		kern_free(parser);
		return ENOMEM;
	}

	/*
	 * Allocates the uniform list: one entry per id, and the elements of the
	 * arrays of descriptors past their first.
	 */
	parser->uniform_capacity = slots + MAX_DESCRIPTOR_ELEMENTS;
	ir->uniforms = kern_calloc(parser->uniform_capacity, sizeof(*ir->uniforms));
	if (ir->uniforms == NULL) {
		drv_gpu_shader_ir_free(ir);
		drv_gpu_spirv_free_ids(parser);
		kern_free(parser);
		return ENOMEM;
	}

	/*
	 * The first pass records types, constants, decorations and interface
	 * variables.
	 */
	error = drv_gpu_spirv_pass_declarations(parser);

	/*
	 * A compute shader's workgroup size is settled once every constant is
	 * declared.
	 */
	if (error == 0)
		error = drv_gpu_spirv_compute_declared(parser);

	/*
	 * A geometry shader must have said what it takes and emits.
	 */
	if (error == 0)
		error = drv_gpu_spirv_geometry_declared(parser);

	/*
	 * The stream starts with room for the common lowerings and grows for
	 * the longer ones; failing to grow is an error, never a silently
	 * shorter shader.
	 */
	if (error == 0) {
		parser->capacity =
		    parser->body_instructions * IR_PER_INSTRUCTION +
		    IR_PER_INSTRUCTION;

		/*
		 * A body of many instructions that lower to nothing (a debug
		 * line, a no-op) starts no larger than a shader may lower to.
		 */
		if (parser->body_instructions > MAX_IR_INSTRUCTIONS / IR_PER_INSTRUCTION)
			parser->capacity = MAX_IR_INSTRUCTIONS + IR_PER_INSTRUCTION;
		ir->instructions =
		    kern_calloc(parser->capacity, sizeof(*ir->instructions));
		if (ir->instructions == NULL)
			error = ENOMEM;
	}

	/*
	 * A terminator adds at most two edges, so the edge list has room for
	 * two per body instruction, and for each case of an OpSwitch.
	 */
	if (error == 0) {
		parser->edge_capacity =
		    2U * parser->body_instructions + parser->switch_edges + 2U;
		parser->edges =
		    kern_calloc(parser->edge_capacity, sizeof(*parser->edges));
		if (parser->edges == NULL)
			error = ENOMEM;
	}

	/* Finds the locals that only ever hold one constant. */
	if (error == 0)
		error = drv_gpu_spirv_find_tables(parser);

	/* The second pass lowers the entry function body. */
	if (error == 0)
		error = drv_gpu_spirv_pass_body(parser);

	/* A failure an emitter latched fails the parse as well. */
	if (error == 0 && parser->error != 0)
		error = parser->error;

	/* A barrier in a loop not every channel entered is checked on the whole IR. */
	if (error == 0 && parser->nested_barrier != 0)
		error = drv_gpu_spirv_check_barriers(parser);

	/* An invariant output keeps every operation as the module states it. */
	if (error == 0 && parser->invariant != 0)
		drv_gpu_spirv_mark_invariant(parser);

	/*
	 * The edge and carried lists and the variables' slots are only needed
	 * while parsing.
	 */
	if (parser->edges != NULL)
		kern_free(parser->edges);
	if (parser->carried != NULL)
		kern_free(parser->carried);
	if (parser->slots != NULL)
		kern_free(parser->slots);
	if (parser->steps != NULL)
		kern_free(parser->steps);
	if (parser->closed != NULL)
		kern_free(parser->closed);

	/*
	 * A failed parse reports the refused instruction and releases
	 * everything.
	 */
	if (error != 0) {
		if (diagnostic != NULL)
			*diagnostic = parser->diag;
		drv_gpu_shader_ir_free(ir);
		drv_gpu_spirv_free_ids(parser);
		kern_free(parser);
		return error;
	}

	/* The id table and decode state are only needed while parsing. */
	drv_gpu_spirv_free_ids(parser);
	kern_free(parser);

	/* Succeeded: the caller owns the IR. */
	*out = ir;
	return 0;
}

/*
 * Releases a parsed shader IR and its lists.
 */
void
drv_gpu_shader_ir_free(
	struct drv_gpu_shader_ir *ir)
{
	/* Nothing was parsed. */
	if (ir == NULL)
		return;

	/* Releases each list the parser allocated. */
	if (ir->instructions != NULL)
		kern_free(ir->instructions);
	if (ir->inputs != NULL)
		kern_free(ir->inputs);
	if (ir->outputs != NULL)
		kern_free(ir->outputs);
	if (ir->uniforms != NULL)
		kern_free(ir->uniforms);

	/* Releases the IR itself. */
	kern_free(ir);

	/*
	 * Succeeded: the parsed shader and its lists have no remaining owner.
	 */
	return;
}

/*
 * Binds gl_ViewIndex to one view: every LOAD_SYSTEM of the view becomes
 * the integer constant `view`.
 *
 * A driver that renders each view of a multiview subpass with the shader
 * compiled for that view, or a shader outside multiview (view 0), binds
 * it here; then the backend never reads the view at run time.  An IR
 * that does not read the view is left as it is.
 */
void
drv_gpu_shader_ir_bind_view(
	struct drv_gpu_shader_ir *ir,
	uint32_t view)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;

	/* A shader that does not read the view is the same for every view. */
	if (ir == NULL || ir->uses_view_index == 0U)
		return;

	/* Turns each read of the view into the constant. */
	for (index = 0U; index < ir->instruction_count; index++) {
		/* Leaves every other instruction alone. */
		inst = &ir->instructions[index];
		if (inst->op != DRV_GPU_IR_LOAD_SYSTEM ||
		    inst->component != DRV_GPU_IR_SYSTEM_VIEW_INDEX)
			continue;

		/* The read of the view becomes the view's number. */
		inst->op = DRV_GPU_IR_ICONST;
		inst->component = 0U;
		inst->immediate = view;
	}

	/* Succeeded: the IR renders the one view. */
	return;
}

/* Records types, constants, decorations and interface variables. */
static int
drv_gpu_spirv_pass_declarations(
	struct drv_gpu_spirv_parser *parser)
{
	int error;
	const uint32_t *word;
	uint32_t offset;
	uint32_t count;
	uint32_t opcode;
	int in_function;

	/* Walks every instruction after the header. */
	in_function = 0;
	offset = SPIRV_HEADER_WORDS;
	while (offset < parser->words) {
		/* Decodes the word count and the opcode of the instruction. */
		word = parser->code + offset;
		count = word[0] >> 16;
		opcode = word[0] & 0xFFFFU;

		/*
		 * An instruction must have a length and end inside the module.
		 */
		if (count == 0U || offset + count > parser->words)
			return EINVAL;

		/*
		 * Function bodies are only counted here, to size the IR stream;
		 * the OpFunction and OpFunctionEnd instructions count as well.
		 */
		if (opcode == OP_FUNCTION)
			in_function = 1;
		if (in_function != 0) {
			parser->body_instructions++;

			/*
			 * An OpSwitch adds an edge per case and one for the
			 * default.
			 */
			if (opcode == OP_SWITCH && count > 3U)
				parser->switch_edges += (count - 3U) / 2U;
			if (opcode == OP_FUNCTION_END)
				in_function = 0;
			offset += count;
			continue;
		}

		/* Records what the module-level instruction declares. */
		error =
		    drv_gpu_spirv_declare(parser, word, count, opcode, offset);
		if (error != 0)
			return error;

		/* Advances to the next module-level declaration. */
		offset += count;
	}

	/* Succeeded: every module-level instruction was interpreted. */
	return 0;
}

/* Records one module-level instruction. */
static int
drv_gpu_spirv_declare(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;

	/* Dispatches on what the instruction declares. */
	switch (opcode) {
	case OP_ENTRY_POINT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_declare_entry_point(parser,
							  word,
							  count,
							  opcode,
							  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_DECORATE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_declare_decoration(parser,
							 word,
							 count,
							 opcode,
							 offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_MEMBER_DECORATE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_declare_member_decoration(parser,
								word,
								count,
								opcode,
								offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_TYPE_VOID:
	case OP_TYPE_BOOL:
	case OP_TYPE_SAMPLER:
	case OP_TYPE_FUNCTION:
	case OP_TYPE_IMAGE:
	case OP_TYPE_INT:
	case OP_TYPE_FLOAT:
	case OP_TYPE_VECTOR:
	case OP_TYPE_MATRIX:
	case OP_TYPE_SAMPLED_IMAGE:
	case OP_TYPE_ARRAY:
	case OP_TYPE_RUNTIME_ARRAY:
	case OP_TYPE_STRUCT:
	case OP_TYPE_POINTER:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_declare_type(parser,
						   word,
						   count,
						   opcode,
						   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_CONSTANT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_declare_constant(parser,
						       word,
						       count,
						       opcode,
						       offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_UNDEF:
		/*
		 * An undefined value, which glslc's optimizer makes of a
		 * component whose value never matters: zero is one of its
		 * values.
		 */
		error = drv_gpu_spirv_declare_undef(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/* Succeeded: the undefined value reads as zero. */
		return 0;

	case OP_CONSTANT_NULL:
		/* The zero of a type, which ANGLE's translator emits for zero vectors. */
		error = drv_gpu_spirv_declare_constant_null(parser,
							    word,
							    count,
							    opcode,
							    offset);
		if (error != 0)
			return error;

		/* Succeeded: every scalar of the constant reads as zero. */
		return 0;

	case OP_CONSTANT_TRUE:
	case OP_CONSTANT_FALSE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_declare_constant_bool(parser,
							    word,
							    count,
							    opcode);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_CONSTANT_COMPOSITE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_declare_constant_composite(parser,
								 word,
								 count,
								 opcode,
								 offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_VARIABLE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_declare_variable(parser,
						       word,
						       count,
						       opcode,
						       offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_EXT_INST_IMPORT:
		/*
		 * An extended instruction set: only its id, which must not be
		 * defined yet, is recorded.
		 */
		record = NULL;
		if (count >= 2U)
			record = drv_gpu_spirv_id(parser, word[1]);
		if (record == NULL || record->kind != ID_NONE)
			return EINVAL;
		record->kind = ID_EXT_SET;
		return 0;

	case OP_NOP:
	case OP_SOURCE_CONTINUED:
	case OP_SOURCE:
	case OP_SOURCE_EXTENSION:
	case OP_NAME:
	case OP_MEMBER_NAME:
	case OP_STRING:
	case OP_LINE:
	case OP_NO_LINE:
	case OP_MODULE_PROCESSED:
	case OP_CAPABILITY:
	case OP_EXTENSION:
	case OP_MEMORY_MODEL:
		/* Module-level instructions without execution semantics. */
		return 0;

	case OP_EXECUTION_MODE:
	case OP_EXECUTION_MODE_ID:
		/*
		 * A compute shader's workgroup size; any other literal mode has
		 * no effect.
		 */
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_declare_execution_mode(parser,
							     word,
							     count,
							     opcode,
							     offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	default:
		break;
	}

	/* Anything else could change the shader and is refused. */
	error = drv_gpu_spirv_refuse(
	    parser,
	    opcode,
	    offset,
	    "module-level instruction that is not interpreted");
	return error;
}

/* Takes the stage from the entry point's execution model. */
static int
drv_gpu_spirv_declare_entry_point(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;

	/* The instruction must name an execution model and an entry. */
	if (count < 3U)
		return EINVAL;

	/* Vertex, fragment, compute and geometry shaders are lowered. */
	if (word[1] == EM_VERTEX) {
		parser->ir->stage = DRV_GPU_STAGE_VERTEX;
	} else if (word[1] == EM_FRAGMENT) {
		parser->ir->stage = DRV_GPU_STAGE_FRAGMENT;
	} else if (word[1] == EM_GL_COMPUTE) {
		parser->ir->stage = DRV_GPU_STAGE_COMPUTE;
	} else if (word[1] == EM_GEOMETRY) {
		parser->ir->stage = DRV_GPU_STAGE_GEOMETRY;
	} else {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "execution model other than Vertex / "
					 "Fragment / GLCompute / Geometry");
		return error;
	}

	/* Succeeded: the stage is known. */
	return 0;
}

/*
 * Interprets one decoration.
 *
 * Interpreted: Location, Binding, DescriptorSet, BuiltIn, Block,
 * ArrayStride, Flat (kept for the draw's constant interpolation),
 * NoPerspective (a fragment input interpolated linearly; a vertex shader's
 * output only carries it), NoContraction (carried to the instructions
 * the result is lowered to) and Invariant (every instruction of the shader
 * kept from contraction).  Without effect on this lowering:
 * RelaxedPrecision (a permission to lose precision, never used here) and
 * Centroid (a draw has one sample per pixel, whose centre is the centroid).
 * Anything else could place or qualify data -- components, buffer blocks --
 * and is refused.
 */
static int
drv_gpu_spirv_declare_decoration(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	int ignored;

	/* Resolves the decorated id. */
	record = NULL;
	if (count >= 3U)
		record = drv_gpu_spirv_id(parser, word[1]);
	if (record == NULL)
		return EINVAL;

	/* Records the decoration, or refuses one that is not interpreted. */
	if (word[2] == DEC_LOCATION && count >= 4U) {
		record->has_location = 1U;
		record->location = word[3];
	} else if (word[2] == DEC_INDEX && count >= 4U && word[3] <= 1U) {
		record->index = (uint8_t)word[3];
	} else if (word[2] == DEC_BINDING && count >= 4U) {
		record->has_binding = 1U;
		record->binding = word[3];
	} else if (word[2] == DEC_DESCRIPTOR_SET && count >= 4U) {
		record->has_set = 1U;
		record->set = word[3];
	} else if (word[2] == DEC_BUILTIN && count >= 4U) {
		record->has_builtin = 1U;
		record->builtin = word[3];
	} else if (word[2] == DEC_ARRAY_STRIDE && count >= 4U) {
		record->stride = word[3];
	} else if (word[2] == DEC_FLAT) {
		record->flat = 1U;
	} else if (word[2] == DEC_NO_PERSPECTIVE) {
		record->noperspective = 1U;
	} else if (word[2] == DEC_NO_CONTRACTION) {
		record->no_contraction = 1U;
	} else if (word[2] == DEC_INVARIANT) {
		/* The output is computed the same way in every program. */
		parser->invariant = 1;
	} else if (word[2] == DEC_BUFFER_BLOCK) {
		record->buffer_block = 1U;
	} else if (word[2] == DEC_CENTROID &&
		   (parser->features & DRV_GPU_SPIRV_FEATURE_CENTROID) != 0U) {
		record->centroid = 1U;
	} else if (word[2] == DEC_INPUT_ATTACHMENT_INDEX &&
		   count >= 4U &&
		   (parser->features & DRV_GPU_SPIRV_FEATURE_INPUT_ATTACHMENT) != 0U) {
		record->input_attachment_index = word[3] + 1U;
	} else {
		/* A decoration without effect, or one that is refused. */
		ignored = drv_gpu_spirv_decoration_ignored(word[2]);
		if (ignored == 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "decoration that is not interpreted");
			return error;
		}
	}

	/* Succeeded: the decoration is recorded or has no effect. */
	return 0;
}

/*
 * Reports whether a decoration has no effect on this lowering: Block,
 * RelaxedPrecision and Centroid (one sample per pixel, whose centre is the
 * centroid), NonWritable and NonReadable.
 */
static int
drv_gpu_spirv_decoration_ignored(
	uint32_t decoration)
{
	/* Those without effect in every stage. */
	if (decoration == DEC_BLOCK ||
	    decoration == DEC_RELAXED_PRECISION ||
	    decoration == DEC_CENTROID)
		return 1;

	/*
	 * A storage buffer's access qualifiers change nothing the lowering
	 * does.
	 */
	if (decoration == DEC_NON_WRITABLE || decoration == DEC_NON_READABLE)
		return 1;

	/*
	 * Nor do its coherence and aliasing qualifiers: the code generator
	 * never reorders a memory access, and every access goes to memory
	 * uncached.
	 */
	if (decoration == DEC_COHERENT ||
	    decoration == DEC_VOLATILE ||
	    decoration == DEC_RESTRICT ||
	    decoration == DEC_ALIASED)
		return 1;

	/* Anything else has an effect. */
	return 0;
}

/*
 * Interprets one structure member decoration.
 *
 * Interpreted: Offset, BuiltIn, MatrixStride, ColMajor and RowMajor, an
 * interface block member's Flat and NoPerspective, and Invariant (see
 * drv_gpu_spirv_mark_invariant()); RelaxedPrecision and Centroid have no
 * effect; anything else is refused.
 */
static int
drv_gpu_spirv_declare_member_decoration(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_member *entry;
	uint32_t member;
	int ignored;

	/* Resolves the decorated structure type. */
	record = NULL;
	if (count >= 4U)
		record = drv_gpu_spirv_id(parser, word[1]);
	if (record == NULL)
		return EINVAL;

	/*
	 * Only a structure has members: the decoration comes before the
	 * structure is declared, or names one declared already.
	 */
	if (record->kind != ID_NONE && record->kind != ID_TYPE_STRUCT)
		return EINVAL;

	/* Refuses a member beyond the member table. */
	member = word[2];
	if (member >= MAX_MEMBERS) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "structure with more members than supported");
		return error;
	}

	/* Makes room in the structure's table for the member. */
	error = drv_gpu_spirv_members_reserve(parser, record, member + 1U);
	if (error != 0)
		return error;
	entry = &record->members[member];

	/* Records the decoration, or refuses one that is not interpreted. */
	if (word[3] == DEC_OFFSET && count >= 5U) {
		entry->offset = word[4];
		entry->has_offset = 1U;
	} else if (word[3] == DEC_BUILTIN && count >= 5U) {
		/* Stored plus one, so zero keeps meaning "not a builtin". */
		entry->builtin = word[4] + 1U;
	} else if (word[3] == DEC_MATRIX_STRIDE && count >= 5U) {
		entry->matrix_stride = word[4];
	} else if (word[3] == DEC_ROW_MAJOR) {
		entry->row_major = 1U;
	} else if (word[3] == DEC_COL_MAJOR) {
		entry->row_major = 0U;
	} else if (word[3] == DEC_FLAT) {
		entry->flat = 1U;
	} else if (word[3] == DEC_NO_PERSPECTIVE) {
		entry->noperspective = 1U;
	} else if (word[3] == DEC_CENTROID &&
		   (parser->features & DRV_GPU_SPIRV_FEATURE_CENTROID) != 0U) {
		entry->centroid = 1U;
	} else if (word[3] == DEC_INVARIANT) {
		/* The output is computed the same way in every program. */
		parser->invariant = 1;
	} else {
		/*
		 * A decoration without effect (RelaxedPrecision, Centroid, the
		 * access qualifiers), or one that is refused.
		 */
		ignored = drv_gpu_spirv_decoration_ignored(word[3]);
		if (ignored == 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "member decoration that is not interpreted");
			return error;
		}
	}

	/* Succeeded: the decoration is recorded or has no effect. */
	return 0;
}

/*
 * Records one type declaration.  Its id must be fresh, and every type it is
 * made of declared before it, as SPIR-V orders them: a type never names
 * itself or a later one, so every walk of a type ends, and its nesting is
 * bounded by MAX_DECLARED_TYPE_DEPTH.
 */
static int
drv_gpu_spirv_declare_type(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *length;
	struct drv_gpu_spirv_id *part;
	uint32_t nesting;
	uint32_t index;

	/* Resolves the declared type's id, which must not be defined yet. */
	record = NULL;
	if (count >= 2U)
		record = drv_gpu_spirv_id(parser, word[1]);
	if (record == NULL || record->kind != ID_NONE)
		return EINVAL;

	/* Records the type by its kind; a leaf nests nothing. */
	nesting = 0U;
	switch (opcode) {
	case OP_TYPE_VOID:
		record->kind = ID_TYPE_VOID;
		break;

	case OP_TYPE_BOOL:
		record->kind = ID_TYPE_BOOL;
		break;

	case OP_TYPE_SAMPLER:
		record->kind = ID_TYPE_SAMPLER;
		break;

	case OP_TYPE_IMAGE:
		/*
		 * An image: the type of its texels, its Dim and whether it is
		 * Arrayed.  The texel type is a numeric scalar or void.
		 */
		if (count < 9U)
			return EINVAL;
		part = drv_gpu_spirv_declared_type(parser, word[2]);
		if (part == NULL)
			return EINVAL;
		if (part->kind != ID_TYPE_INT &&
		    part->kind != ID_TYPE_FLOAT &&
		    part->kind != ID_TYPE_VOID)
			return EINVAL;
		record->kind = ID_TYPE_IMAGE;
		record->type = word[2];
		record->image_dim = (uint8_t)word[3];
		record->image_arrayed = (uint8_t)word[5];
		record->image_ms = (uint8_t)word[6];
		record->image_sampled = (uint8_t)word[7];
		record->image_format = (uint8_t)word[8];
		break;

	case OP_TYPE_FUNCTION:
		record->kind = ID_TYPE_FUNCTION;
		break;

	case OP_TYPE_INT:
	case OP_TYPE_FLOAT:
		/* Scalar types: the width decides which ones are lowered. */
		if (count < 3U)
			return EINVAL;
		if (opcode == OP_TYPE_INT) {
			record->kind = ID_TYPE_INT;
		} else {
			record->kind = ID_TYPE_FLOAT;
		}

		/* The width decides which ones are lowered. */
		record->width = (uint8_t)word[2];
		break;

	case OP_TYPE_VECTOR:
		/* A vector of two to four components of a scalar type. */
		if (count < 4U)
			return EINVAL;
		if (word[3] < 2U || word[3] > 4U)
			return EINVAL;
		part = drv_gpu_spirv_declared_type(parser, word[2]);
		if (part == NULL)
			return EINVAL;
		if (part->kind != ID_TYPE_INT &&
		    part->kind != ID_TYPE_FLOAT &&
		    part->kind != ID_TYPE_BOOL)
			return EINVAL;
		record->kind = ID_TYPE_VECTOR;
		record->type = word[2];
		record->count = (uint8_t)word[3];
		nesting = part->nesting + 1U;
		break;

	case OP_TYPE_MATRIX:
		/* A matrix of two to four columns of a vector type. */
		if (count < 4U)
			return EINVAL;
		if (word[3] < 2U || word[3] > 4U)
			return EINVAL;
		part = drv_gpu_spirv_declared_type(parser, word[2]);
		if (part == NULL || part->kind != ID_TYPE_VECTOR)
			return EINVAL;
		record->kind = ID_TYPE_MATRIX;
		record->type = word[2];
		record->count = (uint8_t)word[3];
		nesting = part->nesting + 1U;
		break;

	case OP_TYPE_SAMPLED_IMAGE:
		/* A combined image sampler of an image type. */
		if (count < 3U)
			return EINVAL;
		part = drv_gpu_spirv_declared_type(parser, word[2]);
		if (part == NULL || part->kind != ID_TYPE_IMAGE)
			return EINVAL;
		record->kind = ID_TYPE_SAMPLED_IMAGE;
		record->type = word[2];
		break;

	case OP_TYPE_ARRAY:
		/*
		 * An array: the element type, and the length of its constant.
		 */
		if (count < 4U)
			return EINVAL;
		part = drv_gpu_spirv_member_type(parser, word[2]);
		length = drv_gpu_spirv_id(parser, word[3]);
		if (part == NULL || length == NULL)
			return EINVAL;
		record->kind = ID_TYPE_ARRAY;
		record->type = word[2];
		record->length = 0U;
		if (length->kind == ID_CONSTANT)
			record->length = length->constant;
		nesting = part->nesting + 1U;
		break;

	case OP_TYPE_RUNTIME_ARRAY:
		/*
		 * An array of a storage buffer whose length the buffer decides:
		 * length 0.
		 */
		if (count < 3U)
			return EINVAL;
		part = drv_gpu_spirv_member_type(parser, word[2]);
		if (part == NULL)
			return EINVAL;
		record->kind = ID_TYPE_ARRAY;
		record->type = word[2];
		record->length = 0U;
		nesting = part->nesting + 1U;
		break;

	case OP_TYPE_STRUCT:
		/* A structure with at most MAX_MEMBERS members. */
		if (count - 2U > MAX_MEMBERS) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "structure with more members than supported");
			return error;
		}

		/* Every member is a type declared before; the deepest decides. */
		for (index = 0U; index < count - 2U; index++) {
			part = drv_gpu_spirv_member_type(parser, word[2U + index]);
			if (part == NULL)
				return EINVAL;
			if (part->nesting + 1U > nesting)
				nesting = part->nesting + 1U;
		}

		/* Makes room for every member beside its decorations. */
		error = drv_gpu_spirv_members_reserve(parser, record, count - 2U);
		if (error != 0)
			return error;

		/* Publishes the structure type after validating all member identities. */
		record->kind = ID_TYPE_STRUCT;
		record->count = count - 2U;

		/* Records the type of each member. */
		for (index = 0U; index < count - 2U; index++)
			record->members[index].type = word[2U + index];
		break;

	case OP_TYPE_POINTER:
		/* A pointer: its storage class and pointee type. */
		if (count < 4U)
			return EINVAL;
		part = drv_gpu_spirv_member_type(parser, word[3]);
		if (part == NULL)
			return EINVAL;
		record->kind = ID_TYPE_POINTER;
		record->storage = (uint16_t)word[2];
		record->type = word[3];
		nesting = part->nesting + 1U;
		break;

	default:
		/* Only the opcodes above are routed here. */
		return EINVAL;
	}

	/* Refuses a type nested deeper than any walk of it may go. */
	if (nesting > MAX_DECLARED_TYPE_DEPTH) {
		record->kind = ID_NONE;

		/* Records the refusal in the caller's diagnostic. */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "type nested deeper than supported");
		return error;
	}
	record->nesting = (uint8_t)nesting;

	/* Succeeded: the type is recorded. */
	return 0;
}

/*
 * Returns the record of a type declared before, or NULL for an id that is
 * not one.
 */
static struct drv_gpu_spirv_id *
drv_gpu_spirv_declared_type(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	struct drv_gpu_spirv_id *type;

	/* Resolves the id, which must be a type. */
	type = drv_gpu_spirv_id(parser, type_id);
	if (type == NULL)
		return NULL;
	if (type->kind < ID_TYPE_VOID || type->kind > ID_TYPE_FUNCTION)
		return NULL;

	/* Succeeded: the id names a declared type. */
	return type;
}

/*
 * Returns the record of a type declared before that may be what an array,
 * a structure or a pointer holds -- any type but void and a function type
 * -- or NULL.
 */
static struct drv_gpu_spirv_id *
drv_gpu_spirv_member_type(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	struct drv_gpu_spirv_id *type;

	/* Resolves the declared type. */
	type = drv_gpu_spirv_declared_type(parser, type_id);
	if (type == NULL)
		return NULL;

	/* Void and a function type hold no data. */
	if (type->kind == ID_TYPE_VOID || type->kind == ID_TYPE_FUNCTION)
		return NULL;

	/* Succeeded: a type that data can be of. */
	return type;
}

/* Records a scalar constant: 32-bit int or float. */
static int
drv_gpu_spirv_declare_constant(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *type;

	/* Resolves the constant's result id, which must not be defined yet. */
	record = NULL;
	if (count >= 4U)
		record = drv_gpu_spirv_id(parser, word[2]);
	if (record == NULL || record->kind != ID_NONE)
		return EINVAL;

	/* The constant is of a numeric scalar type declared before. */
	type = drv_gpu_spirv_declared_type(parser, word[1]);
	if (type == NULL)
		return EINVAL;
	if (type->kind != ID_TYPE_INT && type->kind != ID_TYPE_FLOAT)
		return EINVAL;

	/*
	 * A constant of more than one word is wider than any value lowered
	 * here.
	 */
	if (count != 4U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "constant wider than 32 bits");
		return error;
	}

	/* Records the constant's type and bits. */
	record->kind = ID_CONSTANT;
	record->type = word[1];
	record->constant = word[3];

	/* Succeeded: the constant becomes IR the first time it is used. */
	return 0;
}

/*
 * Records OpConstantTrue or OpConstantFalse: a Boolean constant of all ones or
 * zero.
 */
static int
drv_gpu_spirv_declare_constant_bool(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode)
{
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *type;

	/* Resolves the constant's result id, which must not be defined yet. */
	record = NULL;
	if (count >= 3U)
		record = drv_gpu_spirv_id(parser, word[2]);
	if (record == NULL || record->kind != ID_NONE)
		return EINVAL;

	/* The constant is of the Boolean type declared before. */
	type = drv_gpu_spirv_declared_type(parser, word[1]);
	if (type == NULL || type->kind != ID_TYPE_BOOL)
		return EINVAL;

	/* Records the constant's type and the bits of its value. */
	record->kind = ID_CONSTANT;
	record->type = word[1];
	if (opcode == OP_CONSTANT_TRUE) {
		record->constant = BOOL_TRUE_BITS;
	} else {
		record->constant = 0U;
	}

	/* Succeeded: the constant becomes IR the first time it is used. */
	return 0;
}

/*
 * Records OpUndef of a float, integer or Boolean scalar or vector as the
 * constant zero (every component): any value is a correct reading of an
 * undefined one.
 */
static int
drv_gpu_spirv_declare_undef(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t components;

	/* Resolves the undefined value's result id, which must not be defined yet. */
	record = NULL;
	if (count == 3U)
		record = drv_gpu_spirv_id(parser, word[2]);
	if (record == NULL || record->kind != ID_NONE)
		return EINVAL;

	/* Only a scalar or a vector reads as one repeated constant. */
	components = drv_gpu_spirv_value_components(parser, word[1]);
	if (components == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "undefined value that is not a scalar or vector");
		return error;
	}

	/* Records the type and the bits of every component. */
	record->kind = ID_CONSTANT;
	record->type = word[1];
	record->constant = 0U;

	/* Succeeded: the value becomes IR the first time it is used. */
	return 0;
}

/*
 * Records OpConstantNull: the zero of its type (SPIR-V 1.6, 3.52.7).  A
 * scalar or vector one is a constant of zero bits in every component, as an
 * undefined value is; a matrix, array or structure one gives zero scalars
 * of its members' kinds in order wherever it is read (see
 * drv_gpu_spirv_null_scalars()).
 */
static int
drv_gpu_spirv_declare_constant_null(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t components;
	uint32_t scalars;

	/* Resolves the constant's result id, which must not be defined yet. */
	record = NULL;
	if (count == 3U)
		record = drv_gpu_spirv_id(parser, word[2]);
	if (record == NULL || record->kind != ID_NONE)
		return EINVAL;

	/* A scalar or a vector is one repeated constant of zero bits. */
	components = drv_gpu_spirv_value_components(parser, word[1]);
	if (components != 0U) {
		record->kind = ID_CONSTANT;
		record->type = word[1];
		record->constant = 0U;
		return 0;
	}

	/* Anything else must be a matrix, an array or a structure of scalars. */
	scalars = drv_gpu_spirv_aggregate_scalars(parser, word[1]);
	if (scalars == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "null constant of a type not made of scalars");
		return error;
	}

	/* Records the type; its zeros become IR where it is read. */
	record->kind = ID_CONSTANT_NULL;
	record->type = word[1];

	/* Succeeded: the null aggregate is recorded. */
	return 0;
}

/*
 * Appends the zero scalars of a type -- a scalar or a vector, a matrix's
 * columns, an array's elements or a structure's members in order -- to the
 * `capacity` entries of `scalars` from `*filled` on, each a new CONST,
 * ICONST or BOOL of zero bits as its scalar's kind is.
 */
static int
drv_gpu_spirv_null_scalars(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id,
	uint32_t *scalars,
	uint32_t capacity,
	uint32_t *filled,
	uint32_t depth)
{
	struct drv_gpu_shader_ir_inst *inst;
	struct drv_gpu_spirv_id *type;
	enum drv_gpu_shader_ir_op op;
	uint32_t components;
	uint32_t value;
	uint32_t index;
	uint32_t parts;
	int error;

	/* Refuses a type nested deeper than a type may be. */
	if (depth > MAX_TYPE_DEPTH)
		return ENOTSUP;
	type = drv_gpu_spirv_id(parser, type_id);
	if (type == NULL)
		return EINVAL;

	/* A scalar or a vector: one zero of its kind in every component. */
	components = drv_gpu_spirv_float_components(parser, type_id);
	op = DRV_GPU_IR_CONST;
	if (components == 0U) {
		components = drv_gpu_spirv_int_components(parser, type_id);
		op = DRV_GPU_IR_ICONST;
	}
	if (components == 0U) {
		components = drv_gpu_spirv_bool_components(parser, type_id);
		op = DRV_GPU_IR_BOOL;
	}
	if (components != 0U) {
		if (components > capacity - *filled)
			return ENOTSUP;
		value = drv_gpu_spirv_new_value(parser);
		inst = drv_gpu_spirv_emit(parser, op, value, 0U, 0U);
		if (inst != NULL)
			inst->immediate = 0U;
		for (index = 0U; index < components; index++)
			scalars[*filled + index] = value;
		*filled += components;
		return 0;
	}

	/* A matrix is its columns, an array its elements: one part type, repeated. */
	parts = 0U;
	if (type->kind == ID_TYPE_MATRIX)
		parts = type->count;
	else if (type->kind == ID_TYPE_ARRAY)
		parts = type->length;
	if (parts != 0U) {
		for (index = 0U; index < parts; index++) {
			error = drv_gpu_spirv_null_scalars(parser,
							   type->type,
							   scalars,
							   capacity,
							   filled,
							   depth + 1U);
			if (error != 0)
				return error;
		}

		/* Succeeded: every part is zero. */
		return 0;
	}

	/* Anything else but a structure is not made of scalars. */
	if (type->kind != ID_TYPE_STRUCT)
		return ENOTSUP;

	/* A structure is its members in order. */
	for (index = 0U; index < type->count; index++) {
		error = drv_gpu_spirv_null_scalars(parser,
						   type->members[index].type,
						   scalars,
						   capacity,
						   filled,
						   depth + 1U);
		if (error != 0)
			return error;
	}

	/* Succeeded: every member is zero. */
	return 0;
}

/*
 * Records a composite constant: a vector of scalar constants, a matrix of
 * vector constants, or an array or a structure of constants.  Its scalars
 * are its constituents' in order, as a value's are (see
 * drv_gpu_spirv_type_size()).  The id must be fresh, and each constituent a
 * constant declared before whose shape is the part of the type it stands
 * for (drv_gpu_spirv_constituent_fits()), so the composite has as many
 * scalars as its type and nests no deeper than its type does.
 */
static int
drv_gpu_spirv_declare_constant_composite(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_spirv_id *constituent;
	uint32_t parts;
	uint32_t part_type;
	uint32_t index;
	int fits;

	/* Resolves the constant's result id, which must not be defined yet. */
	record = NULL;
	if (count >= 3U)
		record = drv_gpu_spirv_id(parser, word[2]);
	if (record == NULL || record->kind != ID_NONE)
		return EINVAL;

	/*
	 * A composite has one constituent at least, and no more than a
	 * structure has members.
	 */
	if (count < 4U || count - 3U > MAX_MEMBERS) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "constant composite of more constituents than supported");
		return error;
	}

	/*
	 * The type is a vector, a matrix, an array or a structure declared
	 * before, with as many parts as the composite has constituents.
	 */
	type = drv_gpu_spirv_declared_type(parser, word[1]);
	if (type == NULL)
		return EINVAL;
	parts = 0U;
	if (type->kind == ID_TYPE_VECTOR ||
	    type->kind == ID_TYPE_MATRIX ||
	    type->kind == ID_TYPE_STRUCT) {
		parts = type->count;
	} else if (type->kind == ID_TYPE_ARRAY) {
		parts = type->length;
	}
	if (parts == 0U || parts != count - 3U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "constant composite whose constituents are not its type's parts");
		return error;
	}

	/* Every constituent must be a constant declared before. */
	for (index = 3U; index < count; index++) {
		constituent = drv_gpu_spirv_id(parser, word[index]);
		if (constituent == NULL)
			return EINVAL;
		if (constituent->kind != ID_CONSTANT &&
		    constituent->kind != ID_CONSTANT_COMPOSITE &&
		    constituent->kind != ID_CONSTANT_NULL) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "constant composite of something that is not a "
			    "constant");
			return error;
		}

		/* The part of the type the constituent stands for. */
		part_type = type->type;
		if (type->kind == ID_TYPE_STRUCT)
			part_type = type->members[index - 3U].type;

		/* Refuses a constituent of another shape than its part. */
		fits = drv_gpu_spirv_constituent_fits(parser,
						      constituent->type,
						      part_type);
		if (fits == 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "constant composite whose constituents are not its type's parts");
			return error;
		}
	}

	/*
	 * Records the type and the constituents; each becomes IR the first time
	 * it is used.
	 */
	error = drv_gpu_spirv_members_reserve(parser, record, count - 3U);
	if (error != 0)
		return error;
	record->kind = ID_CONSTANT_COMPOSITE;
	record->type = word[1];
	record->count = count - 3U;
	for (index = 3U; index < count; index++)
		record->members[index - 3U].type = word[index];

	/* Succeeded: the composite constant is recorded. */
	return 0;
}

/*
 * Tells whether a constituent of type `constituent_type` may stand for a
 * part of type `part_type` of a composite constant: the same type, or a
 * type declared apart with as many scalars that nests no deeper (two
 * declarations of one structure).  Returns 1 or 0.
 */
static int
drv_gpu_spirv_constituent_fits(
	struct drv_gpu_spirv_parser *parser,
	uint32_t constituent_type,
	uint32_t part_type)
{
	struct drv_gpu_spirv_id *constituent;
	struct drv_gpu_spirv_id *part;
	uint32_t constituent_scalars;
	uint32_t part_scalars;
	uint32_t locations;
	int constituent_error;
	int part_error;

	/* The same type fits. */
	if (constituent_type == part_type)
		return 1;

	/* Both must be types, the constituent's no deeper than the part's. */
	constituent = drv_gpu_spirv_declared_type(parser, constituent_type);
	part = drv_gpu_spirv_declared_type(parser, part_type);
	if (constituent == NULL || part == NULL)
		return 0;
	if (constituent->nesting > part->nesting)
		return 0;

	/* Both must be made of as many scalars. */
	constituent_error = drv_gpu_spirv_type_measure(parser,
							constituent_type,
							&constituent_scalars,
							&locations);
	part_error = drv_gpu_spirv_type_measure(parser,
						 part_type,
						 &part_scalars,
						 &locations);
	if (constituent_error != 0 || part_error != 0)
		return 0;
	if (constituent_scalars != part_scalars)
		return 0;

	/* Succeeded: the constituent has the part's shape. */
	return 1;
}

/* Records a module-level (interface) variable. */
static int
drv_gpu_spirv_declare_variable(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t source_shape;
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *type;
	uint32_t storage;
	uint32_t scalars;
	uint32_t locations;
	int buffer_block;

	/* Resolves the variable, which must not be defined yet, and its pointer type. */
	record = NULL;
	if (count >= 4U)
		record = drv_gpu_spirv_id(parser, word[2]);
	if (record == NULL || record->kind != ID_NONE)
		return EINVAL;
	type = drv_gpu_spirv_id(parser, word[1]);
	if (type == NULL)
		return EINVAL;
	if (type->kind != ID_TYPE_POINTER)
		return EINVAL;

	/*
	 * An initializer would give the variable a value this lowering does not
	 * track.
	 */
	if (count > 4U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "variable initializer is not lowered");
		return error;
	}

	/*
	 * Records the variable as a pointer to its pointee, nothing selected
	 * yet; a BufferBlock pointee is a storage buffer.
	 */
	storage = word[3];
	buffer_block = drv_gpu_spirv_is_buffer_block(parser, type->type);
	record->kind = ID_VARIABLE;
	record->storage = (uint16_t)storage;
	record->type = word[1];
	record->var = word[2];
	record->pointee = type->type;
	record->member = -1;
	record->component = -1;
	record->byte_offset = 0U;
	record->component_stride = 4U;
	record->dynamic_index = NO_VALUE;

	/*
	 * A vertex shader's gl_VertexIndex and gl_InstanceIndex are inputs at
	 * the locations the draw fills them at.
	 */
	if (storage == SC_INPUT &&
	    record->has_builtin != 0U &&
	    parser->ir->stage == DRV_GPU_STAGE_VERTEX) {
		if (record->builtin == BUILTIN_VERTEX_INDEX) {
			record->has_location = 1U;
			record->location = DRV_GPU_SHADER_LOCATION_VERTEX_INDEX;
		} else if (record->builtin == BUILTIN_INSTANCE_INDEX) {
			record->has_location = 1U;
			record->location =
			    DRV_GPU_SHADER_LOCATION_INSTANCE_INDEX;
		}
	}

	/*
	 * A fragment shader's gl_FrontFacing, gl_FragCoord and gl_PointCoord
	 * are inputs at the locations of the payload's facing bit and pixel
	 * position and of the point sprite's coordinate.
	 */
	if (storage == SC_INPUT &&
	    record->has_builtin != 0U &&
	    parser->ir->stage == DRV_GPU_STAGE_FRAGMENT) {
		if (record->builtin == BUILTIN_FRONT_FACING) {
			record->has_location = 1U;
			record->location = DRV_GPU_SHADER_LOCATION_FRONT_FACING;
		} else if (record->builtin == BUILTIN_FRAG_COORD) {
			record->has_location = 1U;
			record->location = DRV_GPU_SHADER_LOCATION_FRAG_COORD;
		} else if (record->builtin == BUILTIN_POINT_COORD) {
			record->has_location = 1U;
			record->location = DRV_GPU_SHADER_LOCATION_POINT_COORD;
		} else if (record->builtin == BUILTIN_PRIMITIVE_ID) {
			/*
			 * gl_PrimitiveID: the primitive's number, the same for
			 * all its pixels.
			 */
			record->has_location = 1U;
			record->location = DRV_GPU_SHADER_LOCATION_PRIMITIVE_ID;
			record->flat = 1U;
		} else if (record->builtin == BUILTIN_SAMPLE_MASK &&
			   (parser->features & DRV_GPU_SPIRV_FEATURE_SAMPLE_MASK) != 0U) {
			/*
			 * gl_SampleMaskIn[0]: the samples of the pixel the
			 * primitive covers, read bit for bit.
			 */
			record->has_location = 1U;
			record->location = DRV_GPU_SHADER_LOCATION_SAMPLE_MASK;
			record->flat = 1U;
		} else if (record->builtin == BUILTIN_SAMPLE_ID &&
			   (parser->features & DRV_GPU_SPIRV_FEATURE_SAMPLE_ID) != 0U) {
			/*
			 * gl_SampleID: the number of the sample the invocation
			 * runs for, read bit for bit.
			 */
			record->has_location = 1U;
			record->location = DRV_GPU_SHADER_LOCATION_SAMPLE_ID;
			record->flat = 1U;
		}
	}

	/*
	 * A 16-bit integer is not lowered in an interface's memory (that needs
	 * the 16-bit storage extensions).
	 */
	if ((storage == SC_INPUT ||
	    storage == SC_OUTPUT ||
	    storage == SC_PUSH_CONSTANT ||
	    storage == SC_UNIFORM ||
	    storage == SC_STORAGE_BUFFER)) {
		/* Resolves the declared operand shape before comparing it. */
		source_shape =
		    drv_gpu_spirv_type_has_int16(parser, record->pointee, 0U);

		/* Requires the shape accepted by this lowering operation. */
		if (source_shape != 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "16-bit integer in an input, output, push constant "
			    "or buffer");
			return error;
		}
	}

	/*
	 * The storage class, and a location, decide what the variable is to the
	 * shader.
	 */
	if (storage == SC_INPUT &&
	    record->has_builtin != 0U &&
	    parser->ir->stage == DRV_GPU_STAGE_COMPUTE) {
		error = drv_gpu_spirv_declare_system(parser,
						     record,
						     opcode,
						     offset);
		if (error != 0)
			return error;
	} else if (storage == SC_INPUT &&
		   record->has_builtin != 0U &&
		   drv_gpu_spirv_subgroup_builtin(record->builtin) != 0) {
		/*
		 * A graphics stage's subgroup built-in: a load reads the
		 * constants of a subgroup of one invocation.
		 */
		record->ptr_kind = PTR_SYSTEM;
	} else if (storage == SC_INPUT &&
		   record->has_builtin != 0U &&
		   record->builtin == BUILTIN_VIEW_INDEX) {
		error = drv_gpu_spirv_declare_view_index(parser,
							 record,
							 opcode,
							 offset);
		if (error != 0)
			return error;
	} else if (storage == SC_INPUT &&
		   parser->ir->stage == DRV_GPU_STAGE_GEOMETRY) {
		error = drv_gpu_spirv_declare_geometry_input(parser,
							     record,
							     opcode,
							     offset);
		if (error != 0)
			return error;
	} else if (storage == SC_INPUT && record->has_location != 0U) {
		record->ptr_kind = PTR_INPUT;
		error = drv_gpu_spirv_add_io(parser,
					     word[2],
					     record->pointee,
					     1,
					     opcode,
					     offset);
		if (error != 0)
			return error;
	} else if (storage == SC_OUTPUT && record->has_location != 0U) {
		record->ptr_kind = PTR_OUTPUT;
		error = drv_gpu_spirv_add_io(parser,
					     word[2],
					     record->pointee,
					     0,
					     opcode,
					     offset);
		if (error != 0)
			return error;
	} else if (storage == SC_OUTPUT) {
		record->ptr_kind = PTR_OUTPUT_BLOCK;
	} else if (storage == SC_PUSH_CONSTANT) {
		record->ptr_kind = PTR_PUSH;
	} else if (storage == SC_UNIFORM_CONSTANT) {
		record->ptr_kind = PTR_SAMPLER;
		error = drv_gpu_spirv_add_constant_uniform(parser,
							   word[2],
							   opcode,
							   offset);
		if (error != 0)
			return error;
	} else if (storage == SC_STORAGE_BUFFER ||
		   (storage == SC_UNIFORM && buffer_block != 0)) {
		record->ptr_kind = PTR_SSBO;
		error = drv_gpu_spirv_add_buffer_uniform(parser,
							 word[2],
							 DRV_GPU_IR_UNIFORM_STORAGE,
							 opcode,
							 offset);
		if (error != 0)
			return error;
	} else if (storage == SC_UNIFORM) {
		record->ptr_kind = PTR_UBO;
		error = drv_gpu_spirv_add_buffer_uniform(parser,
							 word[2],
							 DRV_GPU_IR_UNIFORM_BLOCK,
							 opcode,
							 offset);
		if (error != 0)
			return error;
	} else if (storage == SC_WORKGROUP &&
		   parser->ir->stage == DRV_GPU_STAGE_COMPUTE) {
		error = drv_gpu_spirv_declare_shared(parser,
						     record,
						     opcode,
						     offset);
		if (error != 0)
			return error;
	} else if (storage == SC_PRIVATE) {
		error = drv_gpu_spirv_declare_private(parser,
						      record,
						      opcode,
						      offset);
		if (error != 0)
			return error;
	} else {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "variable in a storage class that is not lowered");
		return error;
	}

	/* Only an output remembers what is stored in it. */
	if (record->ptr_kind != PTR_OUTPUT &&
	    record->ptr_kind != PTR_OUTPUT_BLOCK)
		return 0;

	/*
	 * An output remembers what was last stored to each of its interface
	 * slots, four to a location, for a store under a predicate to keep
	 * where the predicate is false; nothing is stored yet.
	 */
	error = drv_gpu_spirv_type_size(parser,
					record->pointee,
					0U,
					&scalars,
					&locations);
	if (error != 0) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "output that is not made of scalars");
		return error;
	}

	/* Allocates the scalar slots carried by this interface variable. */
	error = drv_gpu_spirv_variable_slots(parser, record, 4U * locations);
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "output larger than supported");
		return error;
	}

	/* Succeeded: the variable is part of the interface. */
	return 0;
}

/*
 * Adds the interface locations of an input or an output variable: one entry
 * to each location the type `type_id` takes, from the variable's own
 * location on -- a scalar or a vector one, a matrix one to a column, an
 * array its elements', an interface block its members' in order -- each
 * Flat or NoPerspective as the variable or its block member is.  The type
 * is the variable's pointee, or, for a geometry shader's per-vertex input,
 * the element one input vertex has.  Refuses a variable whose locations run
 * into the ones the draw generates.
 */
static int
drv_gpu_spirv_add_io(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t type_id,
	int is_input,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *variable;
	struct drv_gpu_spirv_id *type;
	uint32_t location;
	uint32_t scalars;
	uint32_t locations;
	uint32_t components;
	uint32_t member;

	/* Resolves the variable and the type whose locations it takes. */
	variable = &parser->ids[id];
	type = drv_gpu_spirv_id(parser, type_id);
	if (type == NULL)
		return EINVAL;

	/*
	 * A scalar or a vector counts its components, float or integer, one
	 * when it holds none.
	 */
	components = drv_gpu_spirv_value_components(parser, type_id);
	if (components == 0U)
		components = 1U;

	/* A location the draw generates is one entry of its own. */
	if (variable->location >= MAX_USER_LOCATION) {
		error = drv_gpu_spirv_add_io_run(parser,
						 is_input,
						 variable->location,
						 1U,
						 components,
						 variable->flat,
						 variable->noperspective,
						 variable->centroid);
		if (error != 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "more interface locations than supported");
			return error;
		}

		/* Succeeded: the declared variable has its storage and interface recorded. */
		return 0;
	}

	/*
	 * A variable that is not an interface block takes its locations with
	 * its own interpolation.
	 */
	location = variable->location;
	if (type->kind != ID_TYPE_STRUCT) {
		error = drv_gpu_spirv_type_size(parser,
						type_id,
						0U,
						&scalars,
						&locations);
		if (error != 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "interface variable that is not made of scalars");
			return error;
		}

		/* Refuses an interface array that extends past the supported user locations. */
		if (location + locations > MAX_USER_LOCATION) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "interface location past the ones supported");
			return error;
		}

		/*
		 * A matrix or an array counts four components to each of its
		 * locations.
		 */
		if (locations > 1U)
			components = 4U;
		error = drv_gpu_spirv_add_io_run(parser,
						 is_input,
						 location,
						 locations,
						 components,
						 variable->flat,
						 variable->noperspective,
						 variable->centroid);
		if (error != 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "more interface locations than supported");
			return error;
		}

		/* Succeeded: the interface array's scalar slots are mapped. */
		return 0;
	}

	/*
	 * An interface block takes its members' locations in order, each with
	 * its own interpolation.
	 */
	for (member = 0U; member < type->count; member++) {
		error = drv_gpu_spirv_type_size(parser,
						type->members[member].type,
						1U,
						&scalars,
						&locations);
		if (error != 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error =
			    drv_gpu_spirv_refuse(parser,
						 opcode,
						 offset,
						 "interface block member that "
						 "is not made of scalars");
			return error;
		}

		/* Refuses a structure member that extends past the supported user locations. */
		if (location + locations > MAX_USER_LOCATION) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "interface location past the ones supported");
			return error;
		}

		/* Appends the member's input or output locations in declaration order. */
		error = drv_gpu_spirv_add_io_run(
		    parser,
		    is_input,
		    location,
		    locations,
		    4U,
		    variable->flat | type->members[member].flat,
		    variable->noperspective |
			type->members[member].noperspective,
		    variable->centroid | type->members[member].centroid);
		if (error != 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "more interface locations than supported");
			return error;
		}

		/* Places the next member after the locations this member occupies. */
		location += locations;
	}

	/* Succeeded: every location of the block is listed. */
	return 0;
}

/*
 * Appends `count` locations from `location` on to the input or the output
 * list, each of `components` components with the interpolation given.
 * Returns ENOSPC when the list has no room for them.
 */
static int
drv_gpu_spirv_add_io_run(
	struct drv_gpu_spirv_parser *parser,
	int is_input,
	uint32_t location,
	uint32_t count,
	uint32_t components,
	uint32_t flat,
	uint32_t noperspective,
	uint32_t centroid)
{
	struct drv_gpu_shader_ir_io *list;
	uint32_t *used;
	uint32_t index;

	/* Picks the input or the output list. */
	if (is_input != 0) {
		list = parser->ir->inputs;
		used = &parser->ir->input_count;
	} else {
		list = parser->ir->outputs;
		used = &parser->ir->output_count;
	}

	/* A list without room for the run refuses it. */
	if (*used + count > parser->io_capacity)
		return ENOSPC;

	/* Records each location of the run. */
	for (index = 0U; index < count; index++) {
		list[*used].location = location + index;
		list[*used].components = components;
		list[*used].type = 0U;
		list[*used].flat = flat;
		list[*used].noperspective = noperspective;
		list[*used].centroid = centroid;
		(*used)++;
	}

	/* Succeeded: the run is listed. */
	return 0;
}

/*
 * Finds the constant tables: the locals every store to which stores the
 * same composite constant, whole.  What such a local reads is the
 * constant's (before its store it is undefined), so it needs no slots and
 * no loop carries it.  Records the constant in each variable's `table`; a
 * local that any other instruction may write, or that is named where the
 * walk does not know it only reads, is left as it is.  Returns ENOMEM when
 * the tables of the walk cannot be had; a malformed stream is left to the
 * pass that lowers it.
 */
static int
drv_gpu_spirv_find_tables(
	struct drv_gpu_spirv_parser *parser)
{
	const uint32_t *word;
	uint32_t *root;
	uint32_t *stored;
	uint32_t offset;
	uint32_t count;
	uint32_t id;

	/* The local each pointer leads to, and the constant stored in each local: 0 for none, NO_VALUE for anything else. */
	root = kern_calloc(2U * (size_t)parser->bound, sizeof(*root));
	if (root == NULL)
		return ENOMEM;
	stored = root + parser->bound;

	/* Walks every instruction; the module's own name no local. */
	offset = SPIRV_HEADER_WORDS;
	while (offset < parser->words) {
		word = parser->code + offset;
		count = word[0] >> 16;
		if (count == 0U || offset + count > parser->words)
			break;
		drv_gpu_spirv_table_use(parser, word, count, word[0] & 0xFFFFU, root, stored);
		offset += count;
	}

	/* Each local with one constant is that constant's table. */
	for (id = 0U; id < parser->bound; id++) {
		if (stored[id] != NO_VALUE)
			parser->ids[id].table = stored[id];
	}

	/* Succeeded: every table is recorded. */
	kern_free(root);
	return 0;
}

/*
 * Takes one instruction into the walk of drv_gpu_spirv_find_tables(): notes
 * a local, a pointer into one and a store, and gives up a local that any
 * other instruction names.
 */
static void
drv_gpu_spirv_table_use(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t *root,
	uint32_t *stored)
{
	struct drv_gpu_spirv_id *constant;
	uint32_t source;
	uint32_t index;
	int literal;

	/* A local is its own root; its initializer is its first store. */
	source = 0U;
	index = 1U;
	if (opcode == OP_VARIABLE && count >= 4U && word[3] == SC_FUNCTION && word[2] < parser->bound) {
		root[word[2]] = word[2];
		if (count < 5U)
			return;
		index = 2U;
		source = word[4];
	}

	/* A chain leads where its base does. */
	if ((opcode == OP_ACCESS_CHAIN || opcode == OP_IN_BOUNDS_ACCESS_CHAIN) && count >= 4U) {
		if (word[2] < parser->bound && word[3] < parser->bound)
			root[word[2]] = root[word[3]];
		return;
	}

	/* A whole store of a composite constant, the same as before it, keeps the table. */
	if (opcode == OP_STORE && count >= 3U)
		source = word[2];
	if (source != 0U && word[index] < parser->bound && root[word[index]] == word[index]) {
		constant = drv_gpu_spirv_id(parser, source);
		if (constant != NULL &&
		    constant->kind == ID_CONSTANT_COMPOSITE &&
		    (stored[word[index]] == 0U || stored[word[index]] == source)) {
			stored[word[index]] = source;
			return;
		}
	}

	/* A load only reads, and a word of some instructions is no id. */
	literal = drv_gpu_spirv_table_literal(opcode);
	if (literal != 0)
		return;

	/* An extended instruction's operands follow its set and its number, which are no pointers. */
	index = 1U;
	if (opcode == OP_EXT_INST)
		index = 5U;

	/* Anything else may write the local of each pointer it names. */
	for (; index < count; index++) {
		if (word[index] < parser->bound && root[word[index]] != 0U)
			stored[root[word[index]]] = NO_VALUE;
	}
}

/*
 * Tells whether an instruction never writes a local: a load, or one with
 * words that are no ids (which may equal a local's) and no pointer operand.
 */
static int
drv_gpu_spirv_table_literal(
	uint32_t opcode)
{
	/* The instructions on images are in one run. */
	if (opcode >= OP_IMAGE_SAMPLE_IMPLICIT_LOD && opcode <= OP_IMAGE_WRITE)
		return 1;

	/* The others by name. */
	switch (opcode) {
	case OP_LOAD:
	case OP_LINE:
	case OP_VECTOR_SHUFFLE:
	case OP_COMPOSITE_EXTRACT:
	case OP_COMPOSITE_INSERT:
	case OP_LOOP_MERGE:
	case OP_SELECTION_MERGE:
	case OP_BRANCH_CONDITIONAL:
	case OP_SWITCH:
		return 1;
	default:
		break;
	}

	/* Succeeded: the instruction may write what it names. */
	return 0;
}

/*
 * Adds a uniform slot for a variable id: a sampled image, or a uniform
 * block whose read range the loads widen (none read yet).  Returns ENOSPC
 * when the list is full.
 */
static int
drv_gpu_spirv_add_uniform(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t kind)
{
	struct drv_gpu_shader_ir_uniform *slot;

	/* Refuses a uniform past the list's room. */
	if (parser->ir->uniform_count >= parser->uniform_capacity)
		return ENOSPC;

	/* Takes the next slot of the uniform list. */
	slot = &parser->ir->uniforms[parser->ir->uniform_count];
	parser->ir->uniform_count++;

	/* Records the descriptor set and binding of the resource, not an array's element. */
	slot->set = parser->ids[id].set;
	slot->binding = parser->ids[id].binding;
	slot->element = 0U;
	slot->kind = kind;
	slot->offset = 0U;
	slot->size = 0U;

	/* Succeeded: the bound resource is recorded in the shader interface. */
	return 0;
}

/* Lowers the body of the entry function. */
static int
drv_gpu_spirv_pass_body(
	struct drv_gpu_spirv_parser *parser)
{
	int error;
	const uint32_t *word;
	uint32_t offset;
	uint32_t count;
	uint32_t opcode;
	uint32_t functions;
	uint32_t first;
	int in_function;

	/*
	 * Walks every instruction after the header, lowering those inside the
	 * function.
	 */
	functions = 0U;
	in_function = 0;
	offset = SPIRV_HEADER_WORDS;
	while (offset < parser->words) {
		/* Decodes the word count and the opcode of the instruction. */
		word = parser->code + offset;
		count = word[0] >> 16;
		opcode = word[0] & 0xFFFFU;

		/*
		 * An instruction must have a length and end inside the module.
		 */
		if (count == 0U || offset + count > parser->words)
			return EINVAL;

		/*
		 * A function opens the body; only one is accepted, since calls
		 * are not lowered.
		 */
		if (opcode == OP_FUNCTION) {
			if (in_function != 0)
				return EINVAL;
			functions++;
			if (functions > 1U) {
				/*
				 * Records the unsupported instruction in the
				 * caller's diagnostic.
				 */
				error = drv_gpu_spirv_refuse(
				    parser,
				    opcode,
				    offset,
				    "more than one function (calls are not "
				    "lowered)");
				return error;
			}

			/* Marks the entry function body as the instruction stream to lower. */
			in_function = 1;
			offset += count;
			continue;
		}

		/* Module-level instructions were handled by the first pass. */
		if (in_function == 0) {
			offset += count;
			continue;
		}

		/*
		 * The end of the function closes the body, after a terminated
		 * block and every construct's merge.
		 */
		if (opcode == OP_FUNCTION_END) {
			if (parser->block == 0U ||
			    parser->terminated == 0 ||
			    parser->depth != 0U ||
			    parser->loop_depth != 0U)
				return EINVAL;
			in_function = 0;
			offset += count;
			continue;
		}

		/*
		 * Lowers one instruction of the body: once for each element of
		 * an array of descriptors its index, known only at run time,
		 * may name.
		 */
		first = parser->ir->instruction_count;
		error = drv_gpu_spirv_lower_elements(parser,
						     word,
						     count,
						     opcode,
						     offset);
		if (error != 0)
			return error;

		/* A failure an emitter latched ends the lowering here. */
		if (parser->error != 0)
			return parser->error;

		/* Refuses a shader whose stream has grown past what a backend takes. */
		if (parser->ir->instruction_count > MAX_IR_INSTRUCTIONS) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(parser,
						     opcode,
						     offset,
						     "shader that lowers to more IR "
						     "instructions than the parser takes");
			return error;
		}

		/* Keeps a precise result's instructions apart for the code generator. */
		drv_gpu_spirv_mark_no_contraction(parser, word, count, opcode, first);

		/* Advances beyond the fully lowered function instruction. */
		offset += count;
	}

	/* A module must hold one complete function. */
	if (in_function != 0 || functions == 0U)
		return EINVAL;

	/* Succeeded: the whole body is lowered. */
	return 0;
}

/*
 * Marks the IR instructions from `first` on, the ones the floating point
 * arithmetic instruction at `word` was lowered to, NoContraction when its
 * result is decorated so.  Only arithmetic can be contracted (SPIR-V 1.6,
 * 3.20: NoContraction applies to the result of an arithmetic instruction);
 * a built-in function (OpExtInst) counts, since its lowering may multiply
 * and add.
 */
static void
drv_gpu_spirv_mark_no_contraction(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t first)
{
	struct drv_gpu_spirv_id *record;
	uint32_t index;

	/* Only arithmetic, whose result id is word 2. */
	if (count < 3U)
		return;
	switch (opcode) {
	case OP_EXT_INST:
	case OP_FNEGATE:
	case OP_FADD:
	case OP_FSUB:
	case OP_FMUL:
	case OP_FDIV:
	case OP_FREM:
	case OP_FMOD:
	case OP_VECTOR_TIMES_SCALAR:
	case OP_MATRIX_TIMES_SCALAR:
	case OP_VECTOR_TIMES_MATRIX:
	case OP_MATRIX_TIMES_VECTOR:
	case OP_MATRIX_TIMES_MATRIX:
	case OP_OUTER_PRODUCT:
	case OP_DOT:
		break;
	default:
		return;
	}

	/* An undecorated result leaves its instructions free to contract. */
	record = drv_gpu_spirv_id(parser, word[2]);
	if (record == NULL || record->no_contraction == 0U)
		return;

	/* Marks every instruction the lowering appended. */
	for (index = first; index < parser->ir->instruction_count; index++)
		parser->ir->instructions[index].no_contraction = 1U;

	/* Succeeded: the instructions are kept apart. */
	return;
}

/*
 * Marks every instruction of the shader NoContraction, as the Invariant
 * decoration asks: two programs that compute an invariant output from the
 * same expression and inputs must get the same bits (GLSL ES 3.00, 4.6.1;
 * GLSL 4.60, 4.8.1), and an operation one code generator fused into a
 * multiply-add in one program but not in the other would round differently.
 * The parser lowers one expression to the same operations wherever it
 * stands, so keeping all of them apart leaves nothing that differs.
 */
static void
drv_gpu_spirv_mark_invariant(
	struct drv_gpu_spirv_parser *parser)
{
	uint32_t index;

	/* Marks the whole instruction stream. */
	for (index = 0U; index < parser->ir->instruction_count; index++)
		parser->ir->instructions[index].no_contraction = 1U;

	/* Succeeded: no instruction may be contracted. */
	return;
}

/* Lowers one instruction of the function body. */
static int
drv_gpu_spirv_lower(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_loop *loop;
	const char *refusal;

	/*
	 * Debug instructions carry no execution semantics, wherever they sit.
	 */
	if (opcode == OP_NOP ||
	    opcode == OP_LINE ||
	    opcode == OP_NO_LINE)
		return 0;

	/* A label opens the next block. */
	if (opcode == OP_LABEL) {
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_label(parser,
						  word,
						  count,
						  opcode,
						  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;
	}

	/*
	 * Every other instruction belongs to an open block, before its
	 * terminator.
	 */
	if (parser->block == 0U || parser->terminated != 0)
		return EINVAL;

	/*
	 * A skippable region ends before the block's merge declaration or
	 * terminator, which lower edges and loop moves.
	 */
	if (opcode == OP_SELECTION_MERGE ||
	    opcode == OP_LOOP_MERGE ||
	    opcode == OP_BRANCH ||
	    opcode == OP_BRANCH_CONDITIONAL ||
	    opcode == OP_SWITCH ||
	    opcode == OP_RETURN ||
	    opcode == OP_KILL ||
	    opcode == OP_UNREACHABLE)
		drv_gpu_spirv_skip_close(parser);

	/*
	 * A loop's body starts at the first instruction of its header that is
	 * not a phi.
	 */
	if (parser->loop_depth != 0U && opcode != OP_PHI) {
		loop = &parser->loops[parser->loop_depth - 1U];
		if (loop->begun == 0 && loop->header == parser->block)
			drv_gpu_spirv_loop_begin(parser, loop);
	}

	/*
	 * A compute shader refuses what its dispatch cannot give it (a parse
	 * with the compute images binds images in a compute shader too).
	 */
	if (parser->ir->stage == DRV_GPU_STAGE_COMPUTE &&
	    (parser->features & DRV_GPU_SPIRV_FEATURE_COMPUTE_IMAGES) == 0U) {
		refusal = drv_gpu_spirv_compute_refusal(opcode);
		if (refusal != NULL) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(parser,
						     opcode,
						     offset,
						     refusal);
			return error;
		}
	}

	/* Dispatches on the instruction. */
	switch (opcode) {
	case OP_RETURN:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_return(parser, opcode, offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_UNREACHABLE:
		/* No channel gets here: the block simply ends. */
		parser->terminated = 1;
		return 0;

	case OP_BRANCH:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_branch(parser,
						   word,
						   count,
						   opcode,
						   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_BRANCH_CONDITIONAL:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_branch_conditional(parser,
							       word,
							       count,
							       opcode,
							       offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_SELECTION_MERGE:
		/*
		 * The next terminator is a selection header's; its construct
		 * ends at this merge block.
		 */
		if (count < 3U)
			return EINVAL;
		parser->pending_merge = word[1];
		return 0;

	case OP_LOOP_MERGE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_loop_merge(parser,
						       word,
						       count,
						       opcode,
						       offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_KILL:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_kill(parser, opcode, offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_PHI:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_phi(parser,
						word,
						count,
						opcode,
						offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_SWITCH:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_switch(parser,
						   word,
						   count,
						   opcode,
						   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_FDIV:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_divide(parser,
						   word,
						   count,
						   opcode,
						   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_FMOD:
	case OP_FREM:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_float_remainder(parser,
							    word,
							    count,
							    opcode,
							    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_FORD_EQUAL:
	case OP_FUNORD_EQUAL:
	case OP_FORD_NOT_EQUAL:
	case OP_FUNORD_NOT_EQUAL:
	case OP_FORD_LESS_THAN:
	case OP_FUNORD_LESS_THAN:
	case OP_FORD_GREATER_THAN:
	case OP_FUNORD_GREATER_THAN:
	case OP_FORD_LESS_THAN_EQUAL:
	case OP_FUNORD_LESS_THAN_EQUAL:
	case OP_FORD_GREATER_THAN_EQUAL:
	case OP_FUNORD_GREATER_THAN_EQUAL:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_compare(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IEQUAL:
	case OP_INOT_EQUAL:
	case OP_UGREATER_THAN:
	case OP_SGREATER_THAN:
	case OP_UGREATER_THAN_EQUAL:
	case OP_SGREATER_THAN_EQUAL:
	case OP_ULESS_THAN:
	case OP_SLESS_THAN:
	case OP_ULESS_THAN_EQUAL:
	case OP_SLESS_THAN_EQUAL:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_integer_compare(parser,
							    word,
							    count,
							    opcode,
							    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_LOGICAL_AND:
	case OP_LOGICAL_OR:
	case OP_LOGICAL_NOT:
	case OP_LOGICAL_EQUAL:
	case OP_LOGICAL_NOT_EQUAL:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_logical(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_ANY:
	case OP_ALL:
		/* Folds the Boolean vector into one Boolean. */
		error = drv_gpu_spirv_lower_any_all(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/* Succeeded: the fold is lowered. */
		return 0;

	case OP_SELECT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_select(parser,
						   word,
						   count,
						   opcode,
						   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_UNDEF:
		/*
		 * An undefined value, which glslc's optimizer makes of a
		 * component whose value never matters: zero is one of its
		 * values.
		 */
		error = drv_gpu_spirv_declare_undef(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/* Succeeded: the undefined value reads as zero. */
		return 0;

	case OP_VARIABLE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_variable(parser,
						     word,
						     count,
						     opcode,
						     offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_ACCESS_CHAIN:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_access_chain(parser,
							 word,
							 count,
							 opcode,
							 offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_LOAD:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_load(parser,
						 word,
						 count,
						 opcode,
						 offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_STORE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_store(parser,
						  word,
						  count,
						  opcode,
						  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_ATOMIC_EXCHANGE:
	case OP_ATOMIC_COMPARE_EXCHANGE:
	case OP_ATOMIC_I_INCREMENT:
	case OP_ATOMIC_I_DECREMENT:
	case OP_ATOMIC_I_ADD:
	case OP_ATOMIC_I_SUB:
	case OP_ATOMIC_S_MIN:
	case OP_ATOMIC_U_MIN:
	case OP_ATOMIC_S_MAX:
	case OP_ATOMIC_U_MAX:
	case OP_ATOMIC_AND:
	case OP_ATOMIC_OR:
	case OP_ATOMIC_XOR:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_atomic(parser,
						   word,
						   count,
						   opcode,
						   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IMAGE_TEXEL_POINTER:
		/* Only a parse with the storage images lowers it. */
		if ((parser->features & DRV_GPU_SPIRV_FEATURE_STORAGE_IMAGE) == 0U)
			break;

		/* Names the texel. */
		error = drv_gpu_spirv_lower_texel_pointer(parser,
							  word,
							  count,
							  opcode,
							  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_ATOMIC_LOAD:
	case OP_ATOMIC_STORE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_atomic_access(parser,
							  word,
							  count,
							  opcode,
							  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_ARRAY_LENGTH:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_array_length(parser,
							 word,
							 count,
							 opcode,
							 offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_CONTROL_BARRIER:
	case OP_MEMORY_BARRIER:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_barrier(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_GROUP_NON_UNIFORM_ELECT:
		/* subgroupElect(): the one invocation of its subgroup. */
		error = drv_gpu_spirv_lower_elect(parser,
						  word,
						  count,
						  opcode,
						  offset);
		if (error != 0)
			return error;

		/* Succeeded: the election is lowered. */
		return 0;

	case OP_GROUP_NON_UNIFORM_ALL:
	case OP_GROUP_NON_UNIFORM_ANY:
	case OP_GROUP_NON_UNIFORM_ALL_EQUAL:
	case OP_GROUP_NON_UNIFORM_BROADCAST:
	case OP_GROUP_NON_UNIFORM_BROADCAST_FIRST:
	case OP_GROUP_NON_UNIFORM_BALLOT:
	case OP_GROUP_NON_UNIFORM_INVERSE_BALLOT:
	case OP_GROUP_NON_UNIFORM_BALLOT_BIT_EXTRACT:
	case OP_GROUP_NON_UNIFORM_BALLOT_BIT_COUNT:
	case OP_GROUP_NON_UNIFORM_BALLOT_FIND_LSB:
	case OP_GROUP_NON_UNIFORM_BALLOT_FIND_MSB:
	case OP_GROUP_NON_UNIFORM_SHUFFLE:
	case OP_GROUP_NON_UNIFORM_SHUFFLE_XOR:
	case OP_GROUP_NON_UNIFORM_SHUFFLE_UP:
	case OP_GROUP_NON_UNIFORM_SHUFFLE_DOWN:
	case OP_GROUP_NON_UNIFORM_QUAD_BROADCAST:
	case OP_GROUP_NON_UNIFORM_QUAD_SWAP:
		/* A vote, a broadcast, a ballot or a shuffle of one invocation. */
		error = drv_gpu_spirv_lower_group(parser,
						  word,
						  count,
						  opcode,
						  offset);
		if (error != 0)
			return error;

		/* Succeeded: the group operation is lowered. */
		return 0;

	case OP_EMIT_VERTEX:
	case OP_END_PRIMITIVE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_emit(parser, opcode, offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_FADD:
	case OP_FSUB:
	case OP_FMUL:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_arithmetic(parser,
						       word,
						       count,
						       opcode,
						       offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IADD:
	case OP_ISUB:
	case OP_IMUL:
	case OP_UDIV:
	case OP_SDIV:
	case OP_UMOD:
	case OP_SREM:
	case OP_SMOD:
	case OP_SHIFT_RIGHT_LOGICAL:
	case OP_SHIFT_RIGHT_ARITHMETIC:
	case OP_SHIFT_LEFT_LOGICAL:
	case OP_BITWISE_OR:
	case OP_BITWISE_XOR:
	case OP_BITWISE_AND:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_integer(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IS_NAN:
	case OP_IS_INF:
		/* Tests the class of each float. */
		error = drv_gpu_spirv_lower_float_class(parser,
							word,
							count,
							opcode,
							offset);
		if (error != 0)
			return error;

		/* Succeeded: the class tests are lowered. */
		return 0;

	case OP_BIT_FIELD_INSERT:
	case OP_BIT_FIELD_S_EXTRACT:
	case OP_BIT_FIELD_U_EXTRACT:
		/* Inserts or extracts a field of bits. */
		error = drv_gpu_spirv_lower_bit_field(parser,
						      word,
						      count,
						      opcode,
						      offset);
		if (error != 0)
			return error;

		/* Succeeded: the bit field is lowered. */
		return 0;

	case OP_BIT_REVERSE:
	case OP_BIT_COUNT:
		/* Reverses or counts the bits. */
		error = drv_gpu_spirv_lower_bit_unary(parser,
						      word,
						      count,
						      opcode,
						      offset);
		if (error != 0)
			return error;

		/* Succeeded: the bit instruction is lowered. */
		return 0;

	case OP_IADD_CARRY:
	case OP_ISUB_BORROW:
	case OP_UMUL_EXTENDED:
	case OP_SMUL_EXTENDED:
		/* Adds, subtracts or multiplies into two words. */
		error = drv_gpu_spirv_lower_extended_integer(parser,
							     word,
							     count,
							     opcode,
							     offset);
		if (error != 0)
			return error;

		/* Succeeded: the extended arithmetic is lowered. */
		return 0;

	case OP_SNEGATE:
	case OP_NOT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_integer_unary(parser,
							  word,
							  count,
							  opcode,
							  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_CONVERT_F_TO_U:
	case OP_CONVERT_F_TO_S:
	case OP_CONVERT_S_TO_F:
	case OP_CONVERT_U_TO_F:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_convert(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_S_CONVERT:
	case OP_U_CONVERT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_width_convert(parser,
							  word,
							  count,
							  opcode,
							  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_BITCAST:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_bitcast(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_VECTOR_TIMES_SCALAR:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_vector_times_scalar(parser,
								word,
								count,
								opcode,
								offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_MATRIX_TIMES_SCALAR:
	case OP_VECTOR_TIMES_MATRIX:
	case OP_MATRIX_TIMES_VECTOR:
	case OP_MATRIX_TIMES_MATRIX:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_matrix_product(parser,
							   word,
							   count,
							   opcode,
							   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_TRANSPOSE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_transpose(parser,
						      word,
						      count,
						      opcode,
						      offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_OUTER_PRODUCT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_outer_product(parser,
							  word,
							  count,
							  opcode,
							  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_FNEGATE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_negate(parser,
						   word,
						   count,
						   opcode,
						   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_DOT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_dot(parser,
						word,
						count,
						opcode,
						offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_COMPOSITE_CONSTRUCT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_construct(parser,
						      word,
						      count,
						      opcode,
						      offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_COMPOSITE_EXTRACT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_extract(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_COMPOSITE_INSERT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_insert(parser,
						   word,
						   count,
						   opcode,
						   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_COPY_OBJECT:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_copy(parser,
						 word,
						 count,
						 opcode,
						 offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_VECTOR_SHUFFLE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_shuffle(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_EXT_INST:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_extended(parser,
						     word,
						     count,
						     opcode,
						     offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IMAGE_SAMPLE_IMPLICIT_LOD:
	case OP_IMAGE_SAMPLE_EXPLICIT_LOD:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_sample(parser,
						   word,
						   count,
						   opcode,
						   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD:
	case OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD:
	case OP_IMAGE_SAMPLE_PROJ_IMPLICIT_LOD:
	case OP_IMAGE_SAMPLE_PROJ_EXPLICIT_LOD:
	case OP_IMAGE_SAMPLE_PROJ_DREF_IMPLICIT_LOD:
	case OP_IMAGE_SAMPLE_PROJ_DREF_EXPLICIT_LOD:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_texture(parser,
						    word,
						    count,
						    opcode,
						    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IMAGE_GATHER:
	case OP_IMAGE_DREF_GATHER:
		/* Lowers a gather of four texels' channel or compares. */
		error = drv_gpu_spirv_lower_gather(parser,
						   word,
						   count,
						   opcode,
						   offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IMAGE_FETCH:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_fetch(parser,
						  word,
						  count,
						  opcode,
						  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IMAGE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_image(parser,
						  word,
						  count,
						  opcode,
						  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IMAGE_READ:
	case OP_IMAGE_WRITE:
		/* Only a parse with the storage images or the input attachments lowers these. */
		if ((parser->features & (DRV_GPU_SPIRV_FEATURE_STORAGE_IMAGE |
					 DRV_GPU_SPIRV_FEATURE_INPUT_ATTACHMENT)) == 0U)
			break;

		/* Lowers the read or the write. */
		if (opcode == OP_IMAGE_READ) {
			error = drv_gpu_spirv_lower_image_read(parser,
							       word,
							       count,
							       opcode,
							       offset);
		} else {
			error = drv_gpu_spirv_lower_image_write(parser,
								word,
								count,
								opcode,
								offset);
		}
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IMAGE_QUERY_SAMPLES:
		/* Only a parse with the sample query lowers it. */
		if ((parser->features & DRV_GPU_SPIRV_FEATURE_QUERY_SAMPLES) == 0U)
			break;

		/* Lowers the query. */
		error = drv_gpu_spirv_lower_query_samples(parser,
							  word,
							  count,
							  opcode,
							  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IMAGE_QUERY_SIZE_LOD:
	case OP_IMAGE_QUERY_SIZE:
	case OP_IMAGE_QUERY_LEVELS:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_query(parser,
						  word,
						  count,
						  opcode,
						  offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_IMAGE_QUERY_LOD:
		/* Lowers the query, or says why the backend has none. */
		error = drv_gpu_spirv_lower_query_lod(parser,
						      word,
						      count,
						      opcode,
						      offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	case OP_DPDX:
	case OP_DPDY:
	case OP_FWIDTH:
	case OP_DPDX_FINE:
	case OP_DPDY_FINE:
	case OP_FWIDTH_FINE:
	case OP_DPDX_COARSE:
	case OP_DPDY_COARSE:
	case OP_FWIDTH_COARSE:
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_derivative(parser,
						       word,
						       count,
						       opcode,
						       offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;

	default:
		break;
	}

	/* The arithmetic of a subgroup of one invocation. */
	if (opcode >= OP_GROUP_NON_UNIFORM_IADD &&
	    opcode <= OP_GROUP_NON_UNIFORM_LOGICAL_XOR) {
		error = drv_gpu_spirv_lower_group_arithmetic(parser,
							     word,
							     count,
							     opcode,
							     offset);
		if (error != 0)
			return error;

		/* Succeeded: the arithmetic is lowered. */
		return 0;
	}

	/*
	 * A skipped instruction would be a different shader, so it is refused.
	 */
	error = drv_gpu_spirv_refuse(
	    parser,
	    opcode,
	    offset,
	    "instruction with execution semantics is not lowered");
	return error;
}

/*
 * Lowers a local variable: not memory, a run of "currently stored" scalars
 * (none yet) -- a scalar, a vector, a matrix, or an array or a structure of
 * them, flattened (see drv_gpu_spirv_type_size()).  An initializer is
 * stored into it where it is declared: the entry function's variables are
 * declared once an invocation, at its first block (a called function's
 * have become stores at each call when it was inlined).
 */
static int
drv_gpu_spirv_lower_variable(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_spirv_id *table;
	uint32_t components;
	uint32_t locations;
	uint32_t store[3];

	/* Resolves the variable and its pointer type. */
	record = NULL;
	type = NULL;
	if (count >= 4U) {
		record = drv_gpu_spirv_id(parser, word[2]);
		type = drv_gpu_spirv_id(parser, word[1]);
	}

	/* The variable must be a fresh id with a pointer type. */
	if (record == NULL || type == NULL)
		return EINVAL;
	if (type->kind != ID_TYPE_POINTER || record->kind != ID_NONE)
		return EINVAL;

	/* A local in another storage class, or with more than an initializer, is refused. */
	if (word[3] != SC_FUNCTION || count > 5U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "local variable with a non-Function "
					 "storage class");
		return error;
	}

	/* A constant table larger than a value of computation needs no slots. */
	error = drv_gpu_spirv_type_measure(parser, type->type, &components, &locations);
	table = drv_gpu_spirv_id(parser, record->table);
	if (error != 0 || components <= MAX_COMPONENTS || table == NULL || table->type != type->type)
		record->table = 0U;

	/* Only what is made of scalars can be tracked as scalars. */
	if (record->table == 0U)
		components = drv_gpu_spirv_aggregate_scalars(parser, type->type);
	if (components == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "local variable that is not made of scalars");
		return error;
	}

	/* Records the local as a pointer to itself. */
	record->kind = ID_VARIABLE;
	record->storage = SC_FUNCTION;
	record->ptr_kind = PTR_LOCAL;
	record->type = word[1];
	record->var = word[2];
	record->pointee = type->type;
	record->member = -1;
	record->component = -1;
	record->dynamic_index = NO_VALUE;

	/* A table's scalars are its constant's, its initializer among its stores. */
	if (record->table != 0U)
		return 0;

	/* Gives it its scalars, none stored until a store. */
	error = drv_gpu_spirv_variable_slots(parser, record, components);
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "local variable larger than supported");
		return error;
	}

	/* Stores the initializer, as an OpStore right after the declaration would. */
	if (count == 5U) {
		store[0] = (3U << 16) | OP_STORE;
		store[1] = word[2];
		store[2] = word[4];
		error = drv_gpu_spirv_lower_store(parser, store, 3U, OP_STORE, offset);
		if (error != 0)
			return error;
	}

	/* Succeeded: the local is ready for stores. */
	return 0;
}

/*
 * Declares a Private variable: a global of one invocation, which no other
 * invocation sees and which lives as long as the invocation does, so it is
 * the entry function's local by another name (the calls are inlined into
 * the one function the parser lowers).  It is a run of "currently stored"
 * scalars, none stored yet, as drv_gpu_spirv_lower_variable() makes for a
 * Function variable.
 */
static int
drv_gpu_spirv_declare_private(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	uint32_t components;

	/* Only what is made of scalars can be tracked as scalars. */
	components = drv_gpu_spirv_aggregate_scalars(parser, record->pointee);
	if (components == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "private variable that is not made of scalars");
		return error;
	}

	/* Gives it its scalars, none stored until a store. */
	record->ptr_kind = PTR_LOCAL;
	error = drv_gpu_spirv_variable_slots(parser, record, components);
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "private variable larger than supported");
		return error;
	}

	/* Succeeded: the variable is ready for stores. */
	return 0;
}

/*
 * Lowers OpAccessChain.
 *
 * Into push constants and uniform blocks: struct members, array elements
 * (one dynamic index at most), matrix columns and vector components, as a
 * byte offset.  Into locals, inputs and outputs: structure members, array
 * elements, matrix columns and vector components, as the first scalar or
 * interface slot addressed (one dynamic index into a local array at most).
 */
static int
drv_gpu_spirv_lower_access_chain(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *base;
	struct drv_gpu_spirv_id *index_record;
	struct drv_gpu_spirv_id *pointee;
	struct drv_gpu_spirv_member *own_members;
	uint32_t own_capacity;
	uint32_t *own_wide;
	uint32_t index;

	/* Resolves the result and the pointer the chain starts from. */
	record = NULL;
	base = NULL;
	if (count >= 4U) {
		record = drv_gpu_spirv_id(parser, word[2]);
		base = drv_gpu_spirv_id(parser, word[3]);
	}

	/* The result must be fresh and the base must be a pointer. */
	if (record == NULL ||
	    base == NULL ||
	    record->kind != ID_NONE)
		return EINVAL;
	if (base->kind != ID_VARIABLE && base->kind != ID_POINTER)
		return EINVAL;

	/*
	 * The chain starts as a copy of the base pointer; a member table the
	 * result's own decorations made, and a scalar table, stay the
	 * result's, so each table keeps one owner.
	 */
	own_members = record->members;
	own_capacity = record->member_capacity;
	own_wide = record->wide;
	*record = *base;
	record->kind = ID_POINTER;
	record->members = own_members;
	record->member_capacity = own_capacity;
	record->wide = own_wide;

	/* Each index selects one level of what the pointer addresses. */
	for (index = 4U; index < count; index++) {
		/* Resolves the index and what the pointer addresses so far. */
		index_record = drv_gpu_spirv_id(parser, word[index]);
		pointee = drv_gpu_spirv_id(parser, record->pointee);
		if (index_record == NULL || pointee == NULL)
			return EINVAL;

		/*
		 * The first index into an array of descriptors chooses the
		 * element; an array the backend does not bind is refused.
		 */
		if (index == 4U &&
		    base->kind == ID_VARIABLE &&
		    base->descriptor_count == 0U &&
		    pointee->kind == ID_TYPE_ARRAY &&
		    (base->ptr_kind == PTR_SAMPLER ||
		    base->ptr_kind == PTR_UBO ||
		    base->ptr_kind == PTR_SSBO)) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "array of descriptors, which this GPU's compiler "
			    "does not bind");
			return error;
		}
		if (record->descriptor_count != 0U &&
		    record->descriptor_chosen == 0U) {
			error = drv_gpu_spirv_chain_descriptor(parser,
							       record,
							       pointee,
							       index_record,
							       word[index],
							       opcode,
							       offset);
			if (error != 0)
				return error;
			continue;
		}

		/*
		 * Memory the draw delivers is addressed in bytes; a compute
		 * built-in by component; a geometry shader's per-vertex input
		 * first by its input vertex; anything else in scalars.
		 */
		if (record->ptr_kind == PTR_PUSH ||
		    record->ptr_kind == PTR_UBO ||
		    record->ptr_kind == PTR_SSBO) {
			error = drv_gpu_spirv_chain_block(parser,
							  record,
							  pointee,
							  index_record,
							  word[index],
							  opcode,
							  offset);
		} else if (record->ptr_kind == PTR_SYSTEM) {
			error = drv_gpu_spirv_chain_system(parser,
							   record,
							   pointee,
							   index_record,
							   opcode,
							   offset);
		} else if (record->ptr_kind == PTR_SHARED) {
			error = drv_gpu_spirv_chain_shared(parser,
							   record,
							   pointee,
							   index_record,
							   word[index],
							   opcode,
							   offset);
		} else if (record->ptr_kind == PTR_VERTEX &&
			   record->vertex_chosen == 0U) {
			error = drv_gpu_spirv_chain_vertex(parser,
							   record,
							   pointee,
							   index_record,
							   word[index],
							   opcode,
							   offset);
		} else {
			error = drv_gpu_spirv_chain_scalars(parser,
							    record,
							    pointee,
							    index_record,
							    word[index],
							    opcode,
							    offset);
		}

		/* Reports why the index could not be followed. */
		if (error != 0)
			return error;
	}

	/* Succeeded: the pointer names what the indices select. */
	return 0;
}

/*
 * Adds step to a block pointer's byte offset, or to a local's scalar
 * index (*byte_offset).  Returns 0, or EINVAL when the sum is past 32
 * bits (decorations no block or local has).
 */
static int
drv_gpu_spirv_offset_add(
	uint32_t *byte_offset,
	uint64_t step)
{
	uint64_t sum;

	/* An offset past 32 bits is of decorations no block has. */
	sum = (uint64_t)*byte_offset + step;
	if (sum > UINT32_MAX)
		return EINVAL;

	/* Succeeded. */
	*byte_offset = (uint32_t)sum;
	return 0;
}

/*
 * Finds the byte of a block pointer's scalar at row of column_index (of
 * columns): by the matrix layout, or by the vector's stride.  Returns 0
 * with it in *place, or EINVAL when it is past the 32-bit offsets of a
 * block.
 */
static int
drv_gpu_spirv_block_place(
	const struct drv_gpu_spirv_id *pointer,
	uint32_t columns,
	uint32_t column_index,
	uint32_t row,
	uint32_t *place)
{
	uint64_t sum;

	/* The scalar's byte, in 64 bits. */
	if (columns > 1U && pointer->row_major != 0U) {
		sum = (uint64_t)pointer->byte_offset +
		      (uint64_t)row * pointer->matrix_stride +
		      (uint64_t)column_index * 4U;
	} else if (columns > 1U) {
		sum = (uint64_t)pointer->byte_offset +
		      (uint64_t)column_index * pointer->matrix_stride +
		      (uint64_t)row * 4U;
	} else {
		sum = (uint64_t)pointer->byte_offset +
		      (uint64_t)row * pointer->component_stride;
	}

	/* A byte past 32 bits is of decorations no block has. */
	if (sum > UINT32_MAX)
		return EINVAL;

	/* Succeeded. */
	*place = (uint32_t)sum;
	return 0;
}

/*
 * Steps a pointer into push constants, a uniform block or a storage buffer
 * one index down: a member by its Offset, an element by the array's
 * ArrayStride (a run-time index is kept for the load), a column by the
 * matrix's MatrixStride and layout, a component by the vector's component
 * stride.
 */
static int
drv_gpu_spirv_chain_block(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	struct drv_gpu_spirv_id *pointee,
	struct drv_gpu_spirv_id *index_record,
	uint32_t index_id,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *column;
	uint32_t selected;
	uint32_t stride;
	uint32_t length;
	int constant;

	/*
	 * A constant index names its element now; any other is an IR integer.
	 */
	stride = 0U;
	length = 0U;
	constant = 0;
	selected = 0U;
	if (index_record->kind == ID_CONSTANT) {
		constant = 1;
		selected = index_record->constant;
	}

	/*
	 * An element of an array, a column of a matrix or a component of a
	 * vector may be selected at run time; a member of a structure may not.
	 */
	if (constant == 0 &&
	    pointee->kind != ID_TYPE_ARRAY &&
	    pointee->kind != ID_TYPE_MATRIX &&
	    pointee->kind != ID_TYPE_VECTOR) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "access chain with a dynamic index "
					 "into something that is not an array");
		return error;
	}

	/* Steps by what the pointer addresses. */
	switch (pointee->kind) {
	case ID_TYPE_STRUCT:
		/*
		 * A member: its Offset, and the layout its decorations give a
		 * matrix.
		 */
		if (selected >= pointee->count)
			return EINVAL;
		if (pointee->members[selected].has_offset == 0U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "block member without an Offset");
			return error;
		}

		/* Adds the selected member's decorated byte offset to the access chain. */
		error = drv_gpu_spirv_offset_add(&record->byte_offset, pointee->members[selected].offset);
		if (error != 0)
			return error;
		record->member = (int32_t)selected;
		record->matrix_stride = pointee->members[selected].matrix_stride;
		record->row_major = pointee->members[selected].row_major;
		record->component_stride = 4U;
		record->pointee = pointee->members[selected].type;
		break;

	case ID_TYPE_ARRAY:
		/*
		 * An element: the array's stride, which the layout must give.
		 */
		if (pointee->stride == 0U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "array without an ArrayStride in a block");
			return error;
		}

		/* A storage buffer's elements are whole words apart. */
		if (record->ptr_kind == PTR_SSBO && (pointee->stride & 3U) != 0U)
			return EINVAL;

		/* A constant index adds its element's offset now. */
		if (constant != 0) {
			if (pointee->length != 0U &&
			    selected >= pointee->length)
				return EINVAL;
			error = drv_gpu_spirv_offset_add(&record->byte_offset, (uint64_t)selected * pointee->stride);
			if (error != 0)
				return error;
		}

		/* What follows the element is addressed from it. */
		stride = pointee->stride;
		length = pointee->length;
		record->component_stride = 4U;
		record->pointee = pointee->type;
		break;

	case ID_TYPE_MATRIX:
		/*
		 * A column: MatrixStride apart when column-major, four bytes
		 * apart when row-major.
		 */
		column = drv_gpu_spirv_id(parser, pointee->type);
		if (column == NULL || selected >= pointee->count)
			return EINVAL;
		if (record->matrix_stride == 0U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "matrix without a MatrixStride in a block");
			return error;
		}

		/* Applies the decorated matrix row or column stride. */
		length = pointee->count;
		if (record->row_major != 0U) {
			stride = 4U;
			error = drv_gpu_spirv_offset_add(&record->byte_offset, (uint64_t)selected * 4U);
			record->component_stride = record->matrix_stride;
		} else {
			stride = record->matrix_stride;
			error = drv_gpu_spirv_offset_add(&record->byte_offset, (uint64_t)selected * record->matrix_stride);
			record->component_stride = 4U;
		}
		if (error != 0)
			return error;

		/* What follows the column is addressed from it. */
		record->pointee = pointee->type;
		break;

	case ID_TYPE_VECTOR:
		/* A component: its stride apart. */
		if (selected >= pointee->count)
			return EINVAL;
		stride = record->component_stride;
		length = pointee->count;
		error = drv_gpu_spirv_offset_add(&record->byte_offset, (uint64_t)selected * record->component_stride);
		if (error != 0)
			return error;
		record->pointee = pointee->type;
		break;

	default:
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "access chain into a scalar");
		return error;
	}

	/* A constant index is wholly in the byte offset. */
	if (constant != 0)
		return 0;

	/* A storage buffer's index is an address: it joins the byte offset. */
	if (record->ptr_kind == PTR_SSBO) {
		error = drv_gpu_spirv_storage_step(parser, record, index_id, stride, opcode, offset);
		if (error != 0)
			return error;
		return 0;
	}

	/* An array of no declared length cannot be selected from. */
	if (length == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "dynamic index into an array longer than supported");
		return error;
	}

	/* A uniform or push constant index is kept for the load. */
	error = drv_gpu_spirv_step_add(parser, record, index_id, stride, length, opcode, offset);
	if (error != 0)
		return error;

	/* Succeeded: the pointer addresses the selected part. */
	return 0;
}

/*
 * Finds the IR integer of an index known only at run time, a 16-bit one made
 * whole; refuses one that is not a single integer.
 */
static int
drv_gpu_spirv_index_scalar(
	struct drv_gpu_spirv_parser *parser,
	uint32_t index_id,
	uint32_t *index,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t scalars[MAX_COMPONENTS];
	uint32_t scalar_count;
	uint32_t index_width;
	int error;

	/* The index is one integer. */
	scalar_count = drv_gpu_spirv_operand(parser, index_id, scalars);
	if (scalar_count != 1U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "dynamic index that is not an integer scalar");
		return error;
	}

	/* A 16-bit index is made whole, signed as SPIR-V's indices are. */
	index_width = drv_gpu_spirv_operand_int_width(parser, index_id);
	*index = drv_gpu_spirv_extend16(parser, scalars[0], index_width, 1);

	/* Succeeded: the index is one IR integer. */
	return 0;
}

/*
 * Adds a run-time index into a storage buffer to the pointer's one byte
 * offset: the first index is kept with its stride; a later one folds the
 * index before it and itself into bytes.
 */
static int
drv_gpu_spirv_storage_step(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	uint32_t index_id,
	uint32_t stride,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t index;
	uint32_t factor;
	uint32_t before;
	uint32_t after;
	int error;

	/* A storage buffer's parts are whole words apart. */
	if ((stride & 3U) != 0U)
		return EINVAL;

	/* Finds the index's IR integer. */
	error = drv_gpu_spirv_index_scalar(parser, index_id, &index, opcode, offset);
	if (error != 0)
		return error;

	/* The first index is kept as it is. */
	if (record->dynamic_index == NO_VALUE) {
		record->dynamic_index = index;
		record->dynamic_stride = stride;
		return 0;
	}

	/* A later one folds the first into bytes, and itself after it. */
	factor = drv_gpu_spirv_integer_constant(parser, record->dynamic_stride);
	before = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IMUL, record->dynamic_index, factor);
	factor = drv_gpu_spirv_integer_constant(parser, stride);
	after = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IMUL, index, factor);
	record->dynamic_index = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IADD, before, after);
	record->dynamic_stride = 1U;

	/* Succeeded: the pointer's offset holds both indices. */
	return 0;
}

/*
 * Writes the steps of a pointer, the first index's first, into steps (of
 * MAX_STEPS) and returns how many there are.
 */
static uint32_t
drv_gpu_spirv_step_list(
	const struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *pointer,
	struct drv_gpu_spirv_step *steps)
{
	uint32_t number;
	uint32_t count;
	uint32_t at;

	/* Counts the steps back from the last. */
	count = 0U;
	for (number = pointer->steps; number != 0U; number = parser->steps[number - 1U].before)
		count++;

	/* Writes them from the last back to the first. */
	at = count;
	for (number = pointer->steps; number != 0U; number = parser->steps[number - 1U].before) {
		at--;
		steps[at] = parser->steps[number - 1U];
	}

	/* Succeeded: how many there are. */
	return count;
}

/*
 * Adds a step to a pointer: its index as one IR integer, the bytes between
 * two parts and how many parts there are.  The table of steps grows as they
 * are added.  Refuses a ninth step, and an index that is not one integer.
 */
static int
drv_gpu_spirv_step_add(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	uint32_t index_id,
	uint32_t stride,
	uint32_t length,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_spirv_step steps[MAX_STEPS];
	struct drv_gpu_spirv_step *grown;
	uint32_t capacity;
	uint32_t count;
	uint32_t index;
	int error;

	/* A pointer carries at most MAX_STEPS indices. */
	count = drv_gpu_spirv_step_list(parser, record, steps);
	if (count >= MAX_STEPS) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "access chain with more dynamic indices than supported");
		return error;
	}

	/* Finds the index's IR integer. */
	error = drv_gpu_spirv_index_scalar(parser, index_id, &index, opcode, offset);
	if (error != 0)
		return error;

	/* A full table grows: to 64 steps at first, doubling after. */
	if (parser->step_count >= parser->step_capacity) {
		capacity = 64U;
		if (parser->step_capacity != 0U)
			capacity = parser->step_capacity * 2U;
		grown = kern_calloc(capacity, sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		if (parser->steps != NULL) {
			kern_memcpy(grown, parser->steps, parser->step_count * sizeof(*grown));
			kern_free(parser->steps);
		}

		/* Publishes the larger table. */
		parser->steps = grown;
		parser->step_capacity = capacity;
	}

	/* The step, chained to the one before. */
	parser->steps[parser->step_count].index = index;
	parser->steps[parser->step_count].stride = stride;
	parser->steps[parser->step_count].length = length;
	parser->steps[parser->step_count].before = record->steps;
	parser->step_count++;
	record->steps = parser->step_count;

	/* Succeeded: the pointer carries the index. */
	return 0;
}

/*
 * Starts the walk over the parts a pointer's run-time indices may pick: makes
 * the comparisons of each index with each number past the first (with zero
 * set, with 0 too, as a store needs).  Refuses more than
 * MAX_DYNAMIC_ELEMENTS parts; a pointer without run-time indices has one
 * part and no comparisons.
 */
static int
drv_gpu_spirv_choice_open(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *pointer,
	struct drv_gpu_spirv_choice *choice,
	int zero,
	uint32_t opcode,
	uint32_t offset)
{
	uint64_t parts;
	uint32_t total;
	uint32_t first;
	uint32_t number;
	uint32_t step;
	int error;

	/* The steps, and where each one's comparisons start. */
	kern_memset(choice, 0, sizeof(*choice));
	choice->count = drv_gpu_spirv_step_list(parser, pointer, choice->steps);
	parts = 1U;
	total = 0U;
	for (step = 0U; step < choice->count; step++) {
		parts *= choice->steps[step].length;
		if (parts > MAX_DYNAMIC_ELEMENTS) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(parser,
						     opcode,
						     offset,
						     "dynamic index into an array longer than supported");
			return error;
		}

		/* The step's comparisons follow the earlier steps'. */
		choice->table[step] = total;
		total += choice->steps[step].length;
	}

	/* Without a run-time index there is nothing to compare. */
	if (choice->count == 0U)
		return 0;

	/* Allocates the Booleans of the comparisons. */
	choice->is = kern_calloc(total, sizeof(*choice->is));
	if (choice->is == NULL)
		return ENOMEM;

	/* Compares each index with each number, step after step. */
	first = 1U;
	if (zero != 0)
		first = 0U;
	for (step = 0U; step < choice->count; step++) {
		for (number = first; number < choice->steps[step].length; number++)
			choice->is[choice->table[step] + number] = drv_gpu_spirv_index_is(parser, choice->steps[step].index, number);
	}

	/* Succeeded: the walk is at the first part. */
	return 0;
}

/*
 * Returns how far the part the walk is at lies from the first: the sum of each
 * step's part times its stride.  A sum past 32 bits is UINT32_MAX, which the
 * addition to a place or the load of the word then refuses.
 */
static uint32_t
drv_gpu_spirv_choice_place(
	const struct drv_gpu_spirv_choice *choice)
{
	uint64_t sum;
	uint32_t step;

	/* Each step's distance. */
	sum = 0U;
	for (step = 0U; step < choice->count; step++) {
		sum += (uint64_t)choice->digit[step] * choice->steps[step].stride;
		if (sum > UINT32_MAX)
			return UINT32_MAX;
	}

	/* Succeeded: the distance in bytes, scalars or slots. */
	return (uint32_t)sum;
}

/*
 * Takes the value read at the part the walk is at and moves on to the next:
 * returns 1 while parts are left, 0 once the picked value is in
 * choice->value[0].  Each step, the last index first, folds the value into
 * what it has picked so far where its index names its part.
 */
static int
drv_gpu_spirv_choice_take(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_choice *choice,
	uint32_t value)
{
	uint32_t step;
	uint32_t at;

	/* Folds the value up the steps that are at their last part. */
	for (step = choice->count; step > 0U; step--) {
		at = step - 1U;
		if (choice->digit[at] != 0U) {
			value = drv_gpu_spirv_select_value(parser,
							   choice->is[choice->table[at] + choice->digit[at]],
							   value,
							   choice->value[at]);
		}
		choice->value[at] = value;

		/* This step has a part left to read. */
		if (choice->digit[at] + 1U < choice->steps[at].length) {
			choice->digit[at]++;
			return 1;
		}
		choice->digit[at] = 0U;
	}

	/* The walk is over, back at the first part. */
	choice->value[0] = value;
	return 0;
}

/*
 * Returns the channels of the block's predicate where every index names the
 * part the walk is at.  The walk has run-time indices, and its comparisons
 * include zero.
 */
static uint32_t
drv_gpu_spirv_choice_hit(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_choice *choice)
{
	uint32_t step;
	uint32_t hit;

	/* Every index names its step's part. */
	hit = PREDICATE_ALWAYS;
	for (step = 0U; step < choice->count; step++)
		hit = drv_gpu_spirv_predicate_and(parser, hit, choice->is[choice->table[step] + choice->digit[step]]);

	/* Succeeded: of those, the channels that run the block. */
	hit = drv_gpu_spirv_predicate_and(parser, parser->predicate, hit);
	return hit;
}

/*
 * Moves the walk to the next part without a value (a store's), the last index
 * fastest: returns 1 while parts are left, 0 once it is back at the first.
 */
static int
drv_gpu_spirv_choice_next(
	struct drv_gpu_spirv_choice *choice)
{
	uint32_t step;
	uint32_t at;

	/* Counts up from the last step, carrying into the earlier ones. */
	for (step = choice->count; step > 0U; step--) {
		at = step - 1U;
		if (choice->digit[at] + 1U < choice->steps[at].length) {
			choice->digit[at]++;
			return 1;
		}
		choice->digit[at] = 0U;
	}

	/* Succeeded: every part has been visited. */
	return 0;
}

/* Frees the comparisons of a walk. */
static void
drv_gpu_spirv_choice_close(
	struct drv_gpu_spirv_choice *choice)
{
	/* A walk without run-time indices has none. */
	if (choice->is != NULL)
		kern_free(choice->is);
	choice->is = NULL;
}

/*
 * Steps a pointer into a local, an input or an output one index down.
 *
 * A local is addressed by its scalars in order, an input or an output by
 * its interface slots, four to a location (drv_gpu_spirv_io_map()), so
 * `component` is the first scalar or slot the pointer addresses.  A
 * structure member, an array element, a matrix column or a vector component
 * is selected by a constant index; an array element, a matrix column or a
 * vector component may also be selected at run time
 * (drv_gpu_spirv_chain_dynamic()), which the load or the store then resolves.
 */
static int
drv_gpu_spirv_chain_scalars(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	struct drv_gpu_spirv_id *pointee,
	struct drv_gpu_spirv_id *index_record,
	uint32_t index_id,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	uint32_t next_type;
	uint32_t scalar_offset;
	uint32_t io_offset;
	uint32_t first;

	/* The first scalar or slot addressed so far. */
	first = 0U;
	if (record->component >= 0)
		first = (uint32_t)record->component;

	/*
	 * An index known only at run time is resolved by the load or the store.
	 */
	if (index_record->kind != ID_CONSTANT) {
		error = drv_gpu_spirv_chain_dynamic(parser,
						    record,
						    pointee,
						    index_id,
						    opcode,
						    offset);
		if (error != 0)
			return error;
		return 0;
	}

	/*
	 * The first structure member selected is the one an output block's
	 * builtin is on.
	 */
	if (pointee->kind == ID_TYPE_STRUCT && record->member < 0)
		record->member = (int32_t)index_record->constant;

	/* Finds the part the constant index selects. */
	error = drv_gpu_spirv_type_step(parser,
					record->pointee,
					index_record->constant,
					&next_type,
					&scalar_offset,
					&io_offset,
					opcode,
					offset);
	if (error != 0)
		return error;

	/* A local counts scalars; an input or an output interface slots. */
	if (record->ptr_kind == PTR_LOCAL) {
		record->component = (int32_t)(first + scalar_offset);
	} else {
		record->component = (int32_t)(first + io_offset);
	}

	/* The pointer now addresses the part. */
	record->pointee = next_type;

	/* Succeeded: the pointer names the selected part. */
	return 0;
}

/*
 * Steps a pointer into a local, an input or an output one index known only
 * at run time down: an array's element, a matrix's column or a vector's
 * component.  The pointer keeps the index as a step (struct
 * drv_gpu_spirv_step) with the scalars (a local) or the interface slots
 * between two parts, which the load or the store resolves.  Indices that may
 * pick more than MAX_DYNAMIC_ELEMENTS parts together are refused.
 */
static int
drv_gpu_spirv_chain_dynamic(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	struct drv_gpu_spirv_id *pointee,
	uint32_t index_id,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_spirv_step steps[MAX_STEPS];
	uint32_t length;
	uint32_t next_type;
	uint32_t scalar_offset;
	uint32_t io_offset;
	uint32_t second;
	uint32_t stride;
	uint32_t count;
	uint32_t step;
	uint64_t parts;
	int error;

	/* Only the parts of what the parser keeps in scalars or slots are chosen at run time. */
	if (record->ptr_kind != PTR_LOCAL &&
	    record->ptr_kind != PTR_INPUT &&
	    record->ptr_kind != PTR_OUTPUT &&
	    record->ptr_kind != PTR_OUTPUT_BLOCK) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "access chain with a dynamic index "
					 "into something that is not a local, "
					 "an input or an output");
		return error;
	}

	/*
	 * The parts the index chooses among: elements, columns or components.
	 */
	if (pointee->kind == ID_TYPE_ARRAY) {
		length = pointee->length;
	} else if (pointee->kind == ID_TYPE_MATRIX ||
		   pointee->kind == ID_TYPE_VECTOR) {
		length = pointee->count;
	} else {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "dynamic index into a scalar or a structure");
		return error;
	}

	/* An aggregate without parts is malformed. */
	if (length == 0U)
		return EINVAL;

	/*
	 * The distance between two parts is that from the first part to the
	 * second; one part alone needs none.
	 */
	second = 0U;
	if (length > 1U)
		second = 1U;
	error = drv_gpu_spirv_type_step(parser,
					record->pointee,
					second,
					&next_type,
					&scalar_offset,
					&io_offset,
					opcode,
					offset);
	if (error != 0)
		return error;

	/* A local counts scalars; an input or an output interface slots. */
	if (record->ptr_kind == PTR_LOCAL) {
		stride = scalar_offset;
	} else {
		stride = io_offset;
	}

	/* Keeps the index for the load or the store. */
	error = drv_gpu_spirv_step_add(parser, record, index_id, stride, length, opcode, offset);
	if (error != 0)
		return error;

	/* The indices of the chain together pick among no more parts than a walk visits. */
	count = drv_gpu_spirv_step_list(parser, record, steps);
	parts = 1U;
	for (step = 0U; step < count; step++) {
		parts *= steps[step].length;
		if (parts > MAX_DYNAMIC_ELEMENTS) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "dynamic index into more parts than supported");
			return error;
		}
	}

	/* The pointer now addresses the part. */
	record->pointee = next_type;

	/* Succeeded: the pointer names the part the indices choose. */
	return 0;
}

/*
 * Lowers OpLoad from a sampler, a local, an output, an input, push constants or
 * a uniform block.
 */
static int
drv_gpu_spirv_lower_load(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *base;
	struct drv_gpu_spirv_id *variable;
	struct drv_gpu_spirv_id *record;
	uint32_t components;
	uint32_t loaded;
	uint32_t limit;

	/* Resolves the pointer loaded through. */
	base = NULL;
	if (count >= 4U)
		base = drv_gpu_spirv_id(parser, word[3]);
	if (base == NULL)
		return EINVAL;
	if (base->kind != ID_VARIABLE && base->kind != ID_POINTER)
		return EINVAL;

	/* Resolves the variable the pointer leads to. */
	variable = drv_gpu_spirv_id(parser, base->var);
	if (variable == NULL)
		return EINVAL;

	/*
	 * A sampler load names the combined image sampler, and the element of
	 * an array of them; it emits nothing.
	 */
	if (base->ptr_kind == PTR_SAMPLER) {
		record = drv_gpu_spirv_id(parser, word[2]);
		if (record == NULL || record->kind != ID_NONE)
			return EINVAL;
		if (base->descriptor_count != 0U && base->descriptor_chosen == 0U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "load of a whole array of descriptors");
			return error;
		}
		record->kind = ID_SAMPLED_IMAGE;
		record->binding = variable->binding;
		record->set = variable->set;
		record->type = base->pointee;
		drv_gpu_spirv_descriptor_copy(record, base);
		return 0;
	}

	/*
	 * Anything else must load what is made of scalars, no more than a value
	 * holds (from a local, an array or a structure value of up to
	 * MAX_VALUE_SCALARS), as much as the pointee holds.
	 */
	components = drv_gpu_spirv_aggregate_scalars(parser, base->pointee);
	limit = MAX_COMPONENTS;
	if (base->ptr_kind == PTR_LOCAL)
		limit = MAX_VALUE_SCALARS;
	if (components == 0U || components > limit) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "load of something that is not made "
					 "of scalars, or larger than a value");
		return error;
	}

	/* Resolves an aggregate load using its scalar storage size. */
	loaded = drv_gpu_spirv_aggregate_scalars(parser, word[1]);
	if (components != loaded) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "load of something that is not made "
					 "of scalars, or larger than a value");
		return error;
	}

	/* Loads by what the pointer addresses. */
	if (base->ptr_kind == PTR_LOCAL) {
		error = drv_gpu_spirv_lower_load_local(parser,
						       word,
						       base,
						       variable,
						       components,
						       opcode,
						       offset);
	} else if (base->ptr_kind == PTR_OUTPUT ||
		   base->ptr_kind == PTR_OUTPUT_BLOCK) {
		error = drv_gpu_spirv_lower_load_output(parser,
							word,
							base,
							variable,
							components,
							opcode,
							offset);
	} else if (base->ptr_kind == PTR_INPUT) {
		error = drv_gpu_spirv_lower_load_input(parser,
						       word,
						       base,
						       variable,
						       components,
						       opcode,
						       offset);
	} else if (base->ptr_kind == PTR_PUSH || base->ptr_kind == PTR_UBO) {
		error = drv_gpu_spirv_lower_load_block(parser,
						       word,
						       base,
						       opcode,
						       offset);
	} else if (base->ptr_kind == PTR_SSBO) {
		error = drv_gpu_spirv_lower_storage(parser,
						    word,
						    base,
						    NULL,
						    components,
						    opcode,
						    offset);
	} else if (base->ptr_kind == PTR_SYSTEM) {
		error = drv_gpu_spirv_lower_load_system(parser,
							word,
							base,
							variable,
							components,
							opcode,
							offset);
	} else if (base->ptr_kind == PTR_SHARED) {
		error = drv_gpu_spirv_lower_shared(parser,
						   word,
						   base,
						   NULL,
						   components,
						   opcode,
						   offset);
	} else if (base->ptr_kind == PTR_VERTEX) {
		error = drv_gpu_spirv_lower_load_vertex(parser,
							word,
							base,
							variable,
							components,
							opcode,
							offset);
	} else {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "load through a pointer that is not an input, push "
		    "constant, uniform block, sampler or local");
		return error;
	}

	/* Reports why the load could not be lowered. */
	if (error != 0)
		return error;

	/* Succeeded: the loaded value names its scalars. */
	return 0;
}

/*
 * Lowers a load from a local: store-to-load forwarding, the scalars
 * currently stored in it.  Under run-time indices every part they may pick
 * is read and the named one is selected channel by channel, as a block load
 * selects (drv_gpu_spirv_lower_load_block()).  A scalar never stored reads
 * as zero bits: its value is undefined.
 */
static int
drv_gpu_spirv_lower_load_local(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	const struct drv_gpu_spirv_id *pointer,
	const struct drv_gpu_spirv_id *variable,
	uint32_t components,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_choice choice;
	struct drv_gpu_spirv_step steps[MAX_STEPS];
	uint32_t *scalars;
	uint32_t first;
	uint32_t index;
	uint32_t value;
	uint32_t place;
	uint32_t count;
	uint32_t at;
	int more;

	/* One run-time index into a constant table walks the table part by part. */
	count = drv_gpu_spirv_step_list(parser, pointer, steps);
	if (variable->table != 0U && count == 1U) {
		error = drv_gpu_spirv_load_table(parser, word, pointer, variable, &steps[0], components, opcode, offset);
		return error;
	}

	/* The first scalar the pointer addresses. */
	first = 0U;
	if (pointer->component >= 0)
		first = (uint32_t)pointer->component;

	/*
	 * Under run-time indices, compares each index with the numbers it may
	 * be once for every scalar.
	 */
	error = drv_gpu_spirv_choice_open(parser, pointer, &choice, 0, opcode, offset);
	if (error != 0)
		return error;

	/* The loaded value names scalars already made. */
	record = drv_gpu_spirv_result_wide(parser, word[2], word[1], components, 0);
	if (record == NULL) {
		drv_gpu_spirv_choice_close(&choice);
		return EINVAL;
	}
	scalars = drv_gpu_spirv_value_scalars(record);

	/* Reads each scalar of each part the indices may pick and keeps the one they name. */
	for (index = 0U; index < components; index++) {
		do {
			/* The scalar's place in the part the walk is at. */
			place = drv_gpu_spirv_choice_place(&choice);
			at = first;
			error = drv_gpu_spirv_offset_add(&at, (uint64_t)place + index);
			if (error != 0) {
				drv_gpu_spirv_choice_close(&choice);
				return error;
			}

			/* What the local holds there; past the local is refused. */
			value = drv_gpu_spirv_local_scalar(parser, variable, at);
			if (value == NO_VALUE) {
				drv_gpu_spirv_choice_close(&choice);

				/*
				 * Records the unsupported instruction in the
				 * caller's diagnostic.
				 */
				error = drv_gpu_spirv_refuse(
				    parser,
				    opcode,
				    offset,
				    "load past the end of a local");
				return error;
			}

			/* Picks it where the indices name the part, and moves on. */
			more = drv_gpu_spirv_choice_take(parser, &choice, value);
		} while (more != 0);

		/* The load names the chosen scalar. */
		scalars[index] = choice.value[0];
	}

	/* The comparisons are named by the selections now. */
	drv_gpu_spirv_choice_close(&choice);

	/* Succeeded: the load names the stored scalars. */
	return 0;
}

/*
 * Lowers a load from a constant table under one run-time index: reads the
 * first part, then compares the index with each later part's number and
 * keeps that part where they are equal.  Each part's comparison and
 * constants are made right before its selections, so that a handful of
 * values live at once however long the table is; an index past the table
 * reads the first part.
 */
static int
drv_gpu_spirv_load_table(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	const struct drv_gpu_spirv_id *pointer,
	const struct drv_gpu_spirv_id *variable,
	const struct drv_gpu_spirv_step *step,
	uint32_t components,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_spirv_id *record;
	uint32_t *scalars;
	uint32_t first;
	uint32_t part;
	uint32_t index;
	uint32_t equal;
	uint32_t value;
	int error;

	/* The first scalar the pointer addresses. */
	first = 0U;
	if (pointer->component >= 0)
		first = (uint32_t)pointer->component;

	/* The loaded value names the selections' results. */
	record = drv_gpu_spirv_result_wide(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;
	scalars = drv_gpu_spirv_value_scalars(record);

	/* Every part the index may name, in turn. */
	equal = NO_VALUE;
	for (part = 0U; part < step->length; part++) {
		if (part != 0U)
			equal = drv_gpu_spirv_index_is(parser, step->index, part);

		/* Each scalar of the part, kept where the index names it. */
		for (index = 0U; index < components; index++) {
			value = drv_gpu_spirv_table_scalar(parser, variable, first + part * step->stride + index);
			if (value == NO_VALUE) {
				/* Records the unsupported instruction in the caller's diagnostic. */
				error = drv_gpu_spirv_refuse(parser, opcode, offset, "load past the end of a local");
				return error;
			}
			if (part != 0U)
				value = drv_gpu_spirv_select_value(parser, equal, value, scalars[index]);
			scalars[index] = value;
		}
	}

	/* Succeeded: the load names the chosen scalars. */
	return 0;
}

/*
 * Emits scalar `index` of a constant table, a fresh constant at each read so
 * that it lives no longer than the read needs.  Returns NO_VALUE for a
 * scalar past the table.
 */
static uint32_t
drv_gpu_spirv_table_scalar(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *variable,
	uint32_t index)
{
	struct drv_gpu_shader_ir_inst *inst;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *part;
	struct drv_gpu_spirv_id *type;
	enum drv_gpu_shader_ir_op op;
	uint32_t scalars;
	uint32_t locations;
	uint32_t member;
	uint32_t value;
	uint32_t count;
	int error;

	/* Steps down the composite to the constituent that holds the scalar. */
	record = drv_gpu_spirv_id(parser, variable->table);
	while (record != NULL && record->kind == ID_CONSTANT_COMPOSITE) {
		part = NULL;
		for (member = 0U; member < record->count; member++) {
			/* How many scalars the constituent holds. */
			part = drv_gpu_spirv_id(parser, record->members[member].type);
			if (part == NULL)
				return NO_VALUE;
			error = drv_gpu_spirv_type_measure(parser, part->type, &scalars, &locations);
			if (error != 0)
				return NO_VALUE;

			/* The scalar is in this constituent, or past it. */
			if (index < scalars)
				break;
			index -= scalars;

			/* An array's constituents are of one size: goes straight to the scalar's. */
			type = drv_gpu_spirv_id(parser, record->type);
			if (type != NULL && type->kind == ID_TYPE_ARRAY) {
				member += index / scalars;
				index %= scalars;
			}
		}

		/* Past every constituent there is no scalar. */
		if (member >= record->count)
			return NO_VALUE;
		record = part;
	}

	/* A constituent is an id of the module. */
	if (record == NULL)
		return NO_VALUE;

	/* The scalar's own kind; a null constant's are zero bits whatever they are. */
	op = DRV_GPU_IR_CONST;
	count = drv_gpu_spirv_int_components(parser, record->type);
	if (count != 0U)
		op = DRV_GPU_IR_ICONST;
	count = drv_gpu_spirv_bool_components(parser, record->type);
	if (count != 0U)
		op = DRV_GPU_IR_BOOL;

	/* Emits the constant. */
	value = drv_gpu_spirv_new_value(parser);
	inst = drv_gpu_spirv_emit(parser, op, value, 0U, 0U);
	if (inst != NULL && record->kind == ID_CONSTANT)
		inst->immediate = record->constant;

	/* Succeeded: the scalar's value. */
	return value;
}

/*
 * Returns the value a local's slot holds: NO_VALUE for a slot past the
 * local, zero bits for a slot never stored (its value is undefined).
 */
static uint32_t
drv_gpu_spirv_local_scalar(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *variable,
	uint32_t index)
{
	uint32_t *slot;
	uint32_t zero;

	/* A constant table's scalar is the constant's. */
	if (variable->table != 0U) {
		zero = drv_gpu_spirv_table_scalar(parser, variable, index);
		return zero;
	}

	/* A slot past the local holds nothing. */
	slot = drv_gpu_spirv_variable_slot(parser, variable, index);
	if (slot == NULL)
		return NO_VALUE;

	/* A stored slot holds its value. */
	if (*slot != NO_VALUE)
		return *slot;

	/* A slot never stored reads as zero bits. */
	zero = drv_gpu_spirv_shared_constant(parser,
					     &parser->zero_value,
					     DRV_GPU_IR_CONST,
					     FLOAT_ZERO_BITS);

	/* Succeeded: the zero bits. */
	return zero;
}

/*
 * Lowers a load from an output: the value last written to each of its
 * interface slots (a shader may read back what it wrote).
 */
static int
drv_gpu_spirv_lower_load_output(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	const struct drv_gpu_spirv_id *pointer,
	const struct drv_gpu_spirv_id *variable,
	uint32_t components,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_choice choice;
	uint32_t map[MAX_COMPONENTS];
	uint32_t map_count;
	uint32_t *slot;
	uint32_t first;
	uint32_t index;
	uint32_t place;
	uint32_t at;
	uint32_t value;
	int more;

	/* The first interface slot the pointer addresses. */
	first = 0U;
	if (pointer->component >= 0)
		first = (uint32_t)pointer->component;

	/* Finds the slot of each scalar loaded. */
	map_count = 0U;
	error = drv_gpu_spirv_io_map(parser,
				     pointer->pointee,
				     0U,
				     first,
				     map,
				     &map_count,
				     MAX_COMPONENTS);
	if (error != 0 || map_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "load of an output that is not made of scalars");
		return error;
	}

	/*
	 * Under run-time indices, compares each index with the numbers it may
	 * be once for every scalar.
	 */
	error = drv_gpu_spirv_choice_open(parser, pointer, &choice, 0, opcode, offset);
	if (error != 0)
		return error;

	/* The loaded value names scalars already made. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL) {
		drv_gpu_spirv_choice_close(&choice);
		return EINVAL;
	}

	/* Each slot of each part the indices may pick reads what was written, or zero bits if never stored. */
	for (index = 0U; index < components; index++) {
		do {
			/* The slot of the scalar in the part the walk is at. */
			place = drv_gpu_spirv_choice_place(&choice);
			at = map[index];
			error = drv_gpu_spirv_offset_add(&at, place);
			if (error != 0) {
				drv_gpu_spirv_choice_close(&choice);
				return error;
			}

			/* A slot past the output is refused. */
			slot = drv_gpu_spirv_variable_slot(parser, variable, at);
			if (slot == NULL) {
				drv_gpu_spirv_choice_close(&choice);

				/*
				 * Records the unsupported instruction in the
				 * caller's diagnostic.
				 */
				error = drv_gpu_spirv_refuse(
				    parser,
				    opcode,
				    offset,
				    "load past the end of an output");
				return error;
			}

			/* What was written there, or zero bits. */
			value = *slot;
			if (value == NO_VALUE) {
				value = drv_gpu_spirv_shared_constant(
				    parser,
				    &parser->zero_value,
				    DRV_GPU_IR_CONST,
				    FLOAT_ZERO_BITS);
			}

			/* Picks it where the indices name the part, and moves on. */
			more = drv_gpu_spirv_choice_take(parser, &choice, value);
		} while (more != 0);

		/* The load names the chosen scalar. */
		record->comp[index] = choice.value[0];
	}

	/* The comparisons are named by the selections now. */
	drv_gpu_spirv_choice_close(&choice);

	/* Succeeded: the load names the written scalars. */
	return 0;
}

/*
 * Lowers a load from an input: one input load to each scalar, at the
 * location and component of its interface slot.  An input is floats (a
 * vertex attribute or an interpolated input), or integers or Booleans moved
 * bit for bit: a vertex attribute, a Flat fragment input (the setup's
 * constant, not interpolated) or gl_FrontFacing.  An aggregate is not
 * checked member by member: Vulkan has every integer fragment input Flat.
 * Under run-time indices every part they may pick is loaded and the named
 * one is selected.
 */
static int
drv_gpu_spirv_lower_load_input(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	const struct drv_gpu_spirv_id *pointer,
	const struct drv_gpu_spirv_id *variable,
	uint32_t components,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t map[MAX_COMPONENTS];
	uint32_t map_count;
	uint32_t vector;
	uint32_t floats;
	uint32_t first;
	uint32_t index;
	struct drv_gpu_spirv_choice choice;
	uint32_t place;
	uint32_t at;
	uint32_t value;
	int more;
	int raw;
	int flat;

	/* The first interface slot the pointer addresses. */
	first = 0U;
	if (pointer->component >= 0)
		first = (uint32_t)pointer->component;

	/* Finds the slot of each scalar loaded. */
	map_count = 0U;
	error = drv_gpu_spirv_io_map(parser,
				     pointer->pointee,
				     0U,
				     first,
				     map,
				     &map_count,
				     MAX_COMPONENTS);
	if (error != 0 || map_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "load of an input that is not made of scalars");
		return error;
	}

	/*
	 * A vertex attribute, a Flat fragment input and gl_FrontFacing are
	 * moved bit for bit.
	 */
	raw = 0;
	if (parser->ir->stage == DRV_GPU_STAGE_VERTEX)
		raw = 1;
	if (variable->location == DRV_GPU_SHADER_LOCATION_FRONT_FACING)
		raw = 1;
	flat =
	    drv_gpu_spirv_input_flat(parser, variable->location + map[0] / 4U);
	if (flat != 0)
		raw = 1;

	/* A scalar or a vector interpolated must be floats. */
	vector = drv_gpu_spirv_value_components(parser, word[1]);
	floats = drv_gpu_spirv_float_components(parser, word[1]);
	if (vector != 0U &&
	    floats != components &&
	    raw == 0) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "load of an input that is not a float scalar or vector");
		return error;
	}

	/* Without a run-time index, each scalar is a fresh value read from its location. */
	if (pointer->steps == 0U) {
		record = drv_gpu_spirv_result(parser, word[2], word[1], components, 1);
		if (record == NULL)
			return EINVAL;

		/* Emits one input load to each scalar. */
		for (index = 0U; index < components; index++) {
			inst = drv_gpu_spirv_emit(parser,
						  DRV_GPU_IR_LOAD_INPUT,
						  record->comp[index],
						  0U,
						  0U);
			if (inst != NULL) {
				inst->location = variable->location + map[index] / 4U;
				inst->component = map[index] % 4U;
			}
		}

		/* Succeeded: the load names the input's scalars. */
		return 0;
	}

	/* Compares each index with the numbers it may be once for every scalar. */
	error = drv_gpu_spirv_choice_open(parser, pointer, &choice, 0, opcode, offset);
	if (error != 0)
		return error;

	/* The loaded value names the scalars picked below. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL) {
		drv_gpu_spirv_choice_close(&choice);
		return EINVAL;
	}

	/* Loads each scalar of each part the indices may pick and keeps the one they name. */
	for (index = 0U; index < components; index++) {
		do {
			/* The slot of the scalar in the part the walk is at. */
			place = drv_gpu_spirv_choice_place(&choice);
			at = map[index];
			error = drv_gpu_spirv_offset_add(&at, place);
			if (error != 0) {
				drv_gpu_spirv_choice_close(&choice);
				return error;
			}

			/* Reads that slot's location and component. */
			value = drv_gpu_spirv_new_value(parser);
			inst = drv_gpu_spirv_emit(parser,
						  DRV_GPU_IR_LOAD_INPUT,
						  value,
						  0U,
						  0U);
			if (inst != NULL) {
				inst->location = variable->location + at / 4U;
				inst->component = at % 4U;
			}

			/* Picks it where the indices name the part, and moves on. */
			more = drv_gpu_spirv_choice_take(parser, &choice, value);
		} while (more != 0);

		/* The load names the chosen scalar. */
		record->comp[index] = choice.value[0];
	}

	/* The comparisons are named by the selections now. */
	drv_gpu_spirv_choice_close(&choice);

	/* Succeeded: the load names the input's scalars. */
	return 0;
}

/* Reports whether the input of a location is Flat. */
static int
drv_gpu_spirv_input_flat(
	struct drv_gpu_spirv_parser *parser,
	uint32_t location)
{
	uint32_t index;

	/* Looks the location up among the inputs. */
	for (index = 0U; index < parser->ir->input_count; index++) {
		if (parser->ir->inputs[index].location != location)
			continue;
		if (parser->ir->inputs[index].flat != 0U)
			return 1;
	}

	/* Succeeded: the input is interpolated, or there is none. */
	return 0;
}

/*
 * Emits the Boolean of an integer value being equal to a constant number, and
 * returns it.
 */
static uint32_t
drv_gpu_spirv_index_is(
	struct drv_gpu_spirv_parser *parser,
	uint32_t index,
	uint32_t number)
{
	uint32_t constant;
	uint32_t equal;

	/* The number as an integer constant. */
	constant = drv_gpu_spirv_integer_constant(parser, number);

	/* Succeeded: the comparison. */
	equal =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IEQ, index, constant);
	return equal;
}

/*
 * Lowers a load from push constants or a uniform block: one word per
 * scalar, at the pointer's byte offset plus the scalar's place in the
 * vector or the matrix (MatrixStride and the layout of the member).  Under
 * run-time indices every part they may pick is loaded and the named one is
 * selected: each index compared with each number it may be, the part taken
 * where they are equal.
 */
static int
drv_gpu_spirv_lower_load_block(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	struct drv_gpu_spirv_id *pointer,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_spirv_id *column;
	struct drv_gpu_spirv_choice choice;
	uint32_t columns;
	uint32_t rows;
	uint32_t column_index;
	uint32_t row;
	uint32_t place;
	uint32_t at;
	uint32_t part;
	uint32_t value;
	int more;

	/* Finds the shape of what is loaded: columns of rows. */
	type = drv_gpu_spirv_id(parser, pointer->pointee);
	if (type == NULL)
		return EINVAL;
	columns = 1U;
	rows = 1U;
	if (type->kind == ID_TYPE_VECTOR) {
		rows = type->count;
	} else if (type->kind == ID_TYPE_MATRIX) {
		column = drv_gpu_spirv_id(parser, type->type);
		if (column == NULL)
			return EINVAL;
		columns = type->count;
		rows = column->count;
	}

	/*
	 * A structure or an array is loaded member by member, element by
	 * element, through its own chains.
	 */
	if (type->kind == ID_TYPE_STRUCT || type->kind == ID_TYPE_ARRAY) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "load of a structure or an array from a block");
		return error;
	}

	/* A matrix needs its stride to be read. */
	if (columns > 1U && pointer->matrix_stride == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "matrix without a MatrixStride in a block");
		return error;
	}

	/* The loaded value is fresh scalars named below. */
	record =
	    drv_gpu_spirv_result(parser, word[2], word[1], columns * rows, 0);
	if (record == NULL)
		return EINVAL;

	/*
	 * A uniform block read through run-time indices is read at the part
	 * they name, where the backend reads blocks from memory.
	 */
	if (pointer->steps != 0U &&
	    pointer->ptr_kind == PTR_UBO &&
	    (parser->features & DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS) != 0U) {
		drv_gpu_spirv_load_block_indirect(parser, pointer, record, columns, rows);
		return parser->error;
	}

	/*
	 * Under run-time indices, compares each index with the numbers it may
	 * be once for every scalar.
	 */
	error = drv_gpu_spirv_choice_open(parser, pointer, &choice, 0, opcode, offset);
	if (error != 0)
		return error;

	/* Loads each scalar, column after column. */
	for (column_index = 0U; column_index < columns; column_index++) {
		for (row = 0U; row < rows; row++) {
			/*
			 * The scalar's byte in the value: by the matrix layout,
			 * or by the vector's stride.
			 */
			error = drv_gpu_spirv_block_place(pointer, columns, column_index, row, &place);
			if (error != 0) {
				drv_gpu_spirv_choice_close(&choice);
				return error;
			}

			/* Reads each part the indices may pick and keeps the one they name. */
			do {
				at = place;
				part = drv_gpu_spirv_choice_place(&choice);
				error = drv_gpu_spirv_offset_add(&at, part);
				if (error != 0) {
					drv_gpu_spirv_choice_close(&choice);
					return error;
				}
				value = drv_gpu_spirv_load_word(parser, pointer, at);
				more = drv_gpu_spirv_choice_take(parser, &choice, value);
			} while (more != 0);

			/* The load names the chosen word. */
			record->comp[column_index * rows + row] = choice.value[0];
		}
	}

	/* The comparisons are named by the selections now. */
	drv_gpu_spirv_choice_close(&choice);

	/* A word the parser could not place fails the load. */
	if (parser->error != 0)
		return parser->error;

	/* Succeeded: the load names its scalars. */
	return 0;
}

/*
 * Emits the load of one word of push constants or of a uniform block and
 * returns its value, widening what the shader reads of it.  A word that is
 * not four-byte aligned, or whose end does not fit in 32 bits, latches
 * EINVAL.
 */
static uint32_t
drv_gpu_spirv_load_word(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *pointer,
	uint32_t byte)
{
	struct drv_gpu_shader_ir_uniform *uniform;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t value;
	uint32_t end;

	/* A word starts on a four-byte boundary. */
	if ((byte & 3U) != 0U) {
		parser->error = EINVAL;
		return 0U;
	}

	/* The range the shader reads ends after the word, at a place 32 bits hold. */
	if (byte > UINT32_MAX - 4U) {
		parser->error = EINVAL;
		return 0U;
	}

	/* A push constant widens the push bytes the shader reads. */
	value = drv_gpu_spirv_new_value(parser);
	if (pointer->ptr_kind == PTR_PUSH) {
		inst = drv_gpu_spirv_emit(parser,
					  DRV_GPU_IR_LOAD_PUSH,
					  value,
					  0U,
					  0U);
		if (inst != NULL)
			inst->immediate = byte;
		if (byte + 4U > parser->ir->push_bytes)
			parser->ir->push_bytes = byte + 4U;
		return value;
	}

	/* A uniform block word names its block. */
	inst = drv_gpu_spirv_emit(parser, DRV_GPU_IR_LOAD_UBO, value, 0U, 0U);
	if (inst != NULL) {
		inst->immediate = byte;
		inst->location = pointer->uniform;
	}

	/* Widens the range of the block the shader reads to the word. */
	uniform = &parser->ir->uniforms[pointer->uniform];
	if (uniform->size == 0U) {
		uniform->offset = byte;
		uniform->size = 4U;
	} else {
		end = uniform->offset + uniform->size;
		if (byte < uniform->offset)
			uniform->offset = byte;
		if (byte + 4U > end)
			end = byte + 4U;
		uniform->size = end - uniform->offset;
	}

	/* Succeeded: the word's value. */
	return value;
}

/*
 * Names the scalars of a uniform block load through run-time indices as
 * reads at the part they name: each index, clamped to its last part (a
 * read past an array is undefined; the clamp keeps it inside the block),
 * times its stride, added into one byte offset that every scalar's
 * LOAD_UBO_INDIRECT adds to its own place.  The block's range grows to the
 * words of the last parts.
 */
static void
drv_gpu_spirv_load_block_indirect(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *pointer,
	struct drv_gpu_spirv_id *record,
	uint32_t columns,
	uint32_t rows)
{
	struct drv_gpu_spirv_step steps[MAX_STEPS];
	struct drv_gpu_shader_ir_uniform *uniform;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t count;
	uint32_t step;
	uint32_t length;
	uint32_t last;
	uint32_t parts;
	uint32_t inside;
	uint32_t clamped;
	uint32_t factor;
	uint32_t scaled;
	uint32_t offset;
	uint64_t span;
	uint32_t column_index;
	uint32_t row;
	uint32_t place;
	uint32_t value;
	uint32_t end;
	uint64_t end64;
	int error;

	/* The byte offset of the part the indices name from the first, and the furthest it may lie. */
	count = drv_gpu_spirv_step_list(parser, pointer, steps);
	offset = 0U;
	span = 0U;
	for (step = 0U; step < count; step++) {
		/* A stride that is not of whole words is invalid. */
		if ((steps[step].stride & 3U) != 0U) {
			parser->error = EINVAL;
			return;
		}

		/* The index, or the last part where the index is past them. */
		length = steps[step].length;
		last = drv_gpu_spirv_integer_constant(parser, length - 1U);
		parts = drv_gpu_spirv_integer_constant(parser, length);
		inside = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ULT, steps[step].index, parts);
		clamped = drv_gpu_spirv_new_value(parser);
		inst = drv_gpu_spirv_emit(parser, DRV_GPU_IR_SELECT, clamped, inside, steps[step].index);
		if (inst != NULL)
			inst->src[2] = last;

		/* The part's distance, added to the earlier ones. */
		factor = drv_gpu_spirv_integer_constant(parser, steps[step].stride);
		scaled = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IMUL, clamped, factor);
		if (step == 0U) {
			offset = scaled;
		} else {
			offset = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IADD, offset, scaled);
		}

		/* The furthest a part may lie, held to 32 bits. */
		span += (uint64_t)(length - 1U) * steps[step].stride;
		if (span > UINT32_MAX) {
			parser->error = EINVAL;
			return;
		}
	}

	/* Reads each scalar, column after column, at its place in the element. */
	uniform = &parser->ir->uniforms[pointer->uniform];
	for (column_index = 0U; column_index < columns; column_index++) {
		for (row = 0U; row < rows; row++) {
			/* The scalar's byte in the first element, by the matrix layout or the vector's stride. */
			error = drv_gpu_spirv_block_place(pointer, columns, column_index, row, &place);
			if (error != 0) {
				parser->error = error;
				return;
			}
			if ((place & 3U) != 0U) {
				parser->error = EINVAL;
				return;
			}

			/* The word at the element's offset plus the place. */
			value = drv_gpu_spirv_new_value(parser);
			inst = drv_gpu_spirv_emit(parser, DRV_GPU_IR_LOAD_UBO_INDIRECT, value, offset, 0U);
			if (inst != NULL) {
				inst->immediate = place;
				inst->location = pointer->uniform;
			}
			record->comp[column_index * rows + row] = value;

			/* Widens the block's range to the word in the first part and in the last. */
			end64 = (uint64_t)place + span + 4ULL;
			if (end64 > UINT32_MAX) {
				parser->error = EINVAL;
				return;
			}
			end = (uint32_t)end64;
			if (uniform->size == 0U) {
				uniform->offset = place;
				uniform->size = end - place;
			} else {
				if (end < uniform->offset + uniform->size)
					end = uniform->offset + uniform->size;
				if (place < uniform->offset)
					uniform->offset = place;
				uniform->size = end - uniform->offset;
			}
		}
	}
}

/*
 * Lowers a load from (`scalars` NULL) or a store to (`scalars` the stored
 * values) a storage buffer: one LOAD_STORAGE or STORE_STORAGE of each
 * scalar of a scalar or a vector, at the pointer's byte offset plus the
 * component's, plus the dynamic index times its stride.  A store under a
 * predicate carries it.
 */
static int
drv_gpu_spirv_lower_storage(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	const struct drv_gpu_spirv_id *pointer,
	const uint32_t *scalars,
	uint32_t components,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t index;
	uint32_t byte;
	uint32_t place;
	uint32_t value;

	/* Only a scalar or a vector is moved at once. */
	type = drv_gpu_spirv_id(parser, pointer->pointee);
	if (type == NULL)
		return EINVAL;
	if (type->kind != ID_TYPE_INT &&
	    type->kind != ID_TYPE_FLOAT &&
	    type->kind != ID_TYPE_VECTOR) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "load or store of something that is not a scalar or a "
		    "vector in a storage buffer");
		return error;
	}

	/* A load's result names fresh scalars. */
	record = NULL;
	if (scalars == NULL) {
		record = drv_gpu_spirv_result(parser,
					      word[2],
					      word[1],
					      components,
					      0);
		if (record == NULL)
			return EINVAL;
	}

	/* Each scalar at its byte. */
	for (index = 0U; index < components; index++) {
		byte = pointer->byte_offset;
		error = drv_gpu_spirv_offset_add(&byte, (uint64_t)index * pointer->component_stride);
		if (error != 0)
			return error;
		place = drv_gpu_spirv_storage_offset(parser, pointer, byte);
		if (scalars == NULL) {
			value = drv_gpu_spirv_new_value(parser);
			inst = drv_gpu_spirv_emit(parser,
						  DRV_GPU_IR_LOAD_STORAGE,
						  value,
						  place,
						  0U);
			if (inst != NULL)
				inst->location = pointer->uniform;
			record->comp[index] = value;

			/*
			 * A compute shader's load reads only for the block's
			 * channels: a channel outside it may hold
			 * an offset past the buffer, as after `if (i >= n)
			 * return;`.  So does a load from one element of an
			 * array of buffers indexed at run time, in any stage:
			 * the other channels' offsets are for other buffers.
			 */
			if (inst != NULL &&
			    (parser->ir->stage == DRV_GPU_STAGE_COMPUTE ||
			    parser->descriptor_select != 0) &&
			    parser->predicate != PREDICATE_ALWAYS) {
				inst->src[1] = parser->predicate;
				inst->component = 1U;
			}

			/* The load is recorded; the next component. */
			continue;
		}

		/* A store, predicated when the block is. */
		inst = drv_gpu_spirv_emit(parser,
					  DRV_GPU_IR_STORE_STORAGE,
					  0U,
					  place,
					  scalars[index]);
		if (inst == NULL)
			continue;
		inst->location = pointer->uniform;
		if (parser->predicate != PREDICATE_ALWAYS) {
			inst->src[2] = parser->predicate;
			inst->component = 1U;
		}
	}

	/* A value the parser could not make fails the lowering. */
	if (parser->error != 0)
		return parser->error;

	/* Succeeded: the words are loaded or stored. */
	return 0;
}

/*
 * Returns an IR integer of a storage buffer pointer's byte offset `byte`, plus
 * its dynamic index times the stride.
 */
static uint32_t
drv_gpu_spirv_storage_offset(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *pointer,
	uint32_t byte)
{
	uint32_t constant_scalar;
	uint32_t emitted_scalar;
	uint32_t constant;
	uint32_t scaled;

	/* A word starts on a four-byte boundary. */
	if ((byte & 3U) != 0U)
		parser->error = EINVAL;

	/* The constant part. */
	constant = drv_gpu_spirv_integer_constant(parser, byte);
	if (pointer->dynamic_index == NO_VALUE)
		return constant;

	/* Plus the element the index names. */
	/*
	 * Resolves the scalar operand before constructing its enclosing
	 * operation.
	 */
	constant_scalar =
	    drv_gpu_spirv_integer_constant(parser, pointer->dynamic_stride);
	scaled = drv_gpu_spirv_emit_value(parser,
					  DRV_GPU_IR_IMUL,
					  pointer->dynamic_index,
					  constant_scalar);

	/* Emits the scalar selected by this lowering operation. */
	emitted_scalar =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IADD, scaled, constant);

	/*
	 * Preserves the scalar number while the caller handles a latched
	 * refusal.
	 */
	if (parser->error != 0)
		return emitted_scalar;

	/* Succeeded: reports the generated scalar number. */
	return emitted_scalar;
}

/*
 * Reports 1 when a type is a structure decorated BufferBlock, or an array of
 * one: an old-style storage buffer in the Uniform class, or an array of
 * them.
 */
static int
drv_gpu_spirv_is_buffer_block(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	struct drv_gpu_spirv_id *type;

	/* The pointee structure, or the element of an array of them. */
	type = drv_gpu_spirv_id(parser, type_id);
	if (type != NULL && type->kind == ID_TYPE_ARRAY)
		type = drv_gpu_spirv_id(parser, type->type);
	if (type == NULL || type->kind != ID_TYPE_STRUCT)
		return 0;

	/* Succeeded: decorated or not. */
	if (type->buffer_block != 0U)
		return 1;
	return 0;
}

/* Lowers OpStore to a local, an output or a storage buffer. */
static int
drv_gpu_spirv_lower_store(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *base;
	struct drv_gpu_spirv_id *variable;
	uint32_t scalars[MAX_COMPONENTS];
	uint32_t components;
	uint32_t stored;

	/* Resolves the pointer stored through. */
	base = NULL;
	if (count >= 3U)
		base = drv_gpu_spirv_id(parser, word[1]);
	if (base == NULL)
		return EINVAL;
	if (base->kind != ID_VARIABLE && base->kind != ID_POINTER)
		return EINVAL;

	/* A constant table already holds the one constant ever stored in it. */
	if (base->kind == ID_VARIABLE && base->table != 0U)
		return 0;

	/*
	 * Resolves the variable, the pointee's size and the stored scalars; the
	 * operand may emit a constant, and it does so before the variable is
	 * checked.
	 */
	variable = drv_gpu_spirv_id(parser, base->var);
	components = drv_gpu_spirv_aggregate_scalars(parser, base->pointee);
	stored = drv_gpu_spirv_operand_wide(parser, word[2], scalars);
	if (variable == NULL)
		return EINVAL;

	/*
	 * An array or a structure value of more scalars than a value of
	 * computation holds is stored into a local from its own table.
	 */
	if (stored == 0U &&
	    components > MAX_COMPONENTS &&
	    base->ptr_kind == PTR_LOCAL &&
	    drv_gpu_spirv_is_wide_value(parser, word[2])) {
		error = drv_gpu_spirv_store_wide_local(parser,
						       base,
						       variable,
						       word[2],
						       components,
						       opcode,
						       offset);
		if (error != 0)
			return error;

		/* Succeeded: the local holds the value's scalars. */
		return 0;
	}

	/*
	 * A constant array or structure larger than a value may be (a GLSL
	 * const array of more than sixteen scalars, which the compiler stores
	 * whole into the local it indexes) is stored scalar by scalar.
	 */
	if (stored == 0U &&
	    components > MAX_COMPONENTS &&
	    base->ptr_kind == PTR_LOCAL) {
		error = drv_gpu_spirv_store_constant_local(parser,
							   base,
							   variable,
							   word[2],
							   components,
							   opcode,
							   offset);
		if (error != 0)
			return error;

		/* Succeeded: the local holds the constant's scalars. */
		return 0;
	}

	/*
	 * The stored value must be made of scalars, as many as the pointee
	 * holds.
	 */
	if (components == 0U || stored != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "store of something that is not made of scalars, or not of "
		    "the pointee's size");
		return error;
	}

	/* Stores by what the pointer addresses. */
	if (base->ptr_kind == PTR_LOCAL) {
		error = drv_gpu_spirv_lower_store_local(parser,
							base,
							variable,
							scalars,
							components,
							opcode,
							offset);
	} else if (base->ptr_kind == PTR_OUTPUT ||
		   base->ptr_kind == PTR_OUTPUT_BLOCK) {
		error = drv_gpu_spirv_lower_store_output(parser,
							 base,
							 variable,
							 scalars,
							 components,
							 opcode,
							 offset);
	} else if (base->ptr_kind == PTR_SSBO) {
		error = drv_gpu_spirv_lower_storage(parser,
						    word,
						    base,
						    scalars,
						    components,
						    opcode,
						    offset);
	} else if (base->ptr_kind == PTR_SHARED) {
		error = drv_gpu_spirv_lower_shared(parser,
						   word,
						   base,
						   scalars,
						   components,
						   opcode,
						   offset);
	} else {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "store through a pointer that is not an output, a local or "
		    "a storage buffer");
		return error;
	}

	/* Reports why the store could not be lowered. */
	if (error != 0)
		return error;

	/* Succeeded: the store is lowered. */
	return 0;
}

/*
 * Reports whether `id` is a value of more scalars than a value of
 * computation holds: an array or a structure kept in its own table.
 */
static int
drv_gpu_spirv_is_wide_value(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id)
{
	struct drv_gpu_spirv_id *record;

	/* Only a declared value has scalars of its own. */
	record = drv_gpu_spirv_id(parser, id);
	if (record == NULL || record->kind != ID_VALUE)
		return 0;

	/* Succeeded: whether its scalars are in its own table. */
	return record->wide != NULL;
}

/*
 * Stores an array or a structure value of `components` scalars, more than
 * a value of computation holds, into a local, as any value is stored.  A
 * value of another size, or made inside a loop that has ended, is refused.
 */
static int
drv_gpu_spirv_store_wide_local(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *pointer,
	const struct drv_gpu_spirv_id *variable,
	uint32_t value,
	uint32_t components,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t small[MAX_COMPONENTS];
	uint32_t *scalars;
	uint32_t *table;
	uint32_t count;
	int error;

	/* Takes the value's scalars into a table of their own. */
	count = drv_gpu_spirv_operand_aggregate(parser,
						value,
						small,
						&scalars,
						&table);

	/* Stores them as one value of the pointee's size. */
	error = ENOTSUP;
	if (count != 0U && count == components) {
		error = drv_gpu_spirv_lower_store_local(parser,
							pointer,
							variable,
							scalars,
							components,
							opcode,
							offset);
	}

	/* The table is only needed while the store is lowered. */
	if (table != NULL)
		kern_free(table);

	/* Reports why the value could not be stored. */
	if (error != 0)
		return error;

	/* Succeeded: the local holds the value. */
	return 0;
}

/*
 * Stores a composite constant of more scalars than a value holds into a
 * local: its scalars, constituent after constituent, are gathered into a
 * table as long as the local's pointee and stored as any value is.  A
 * constant that is not made of `components` scalars is refused.
 */
static int
drv_gpu_spirv_store_constant_local(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *pointer,
	const struct drv_gpu_spirv_id *variable,
	uint32_t constant,
	uint32_t components,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t *scalars;
	uint32_t filled;
	int error;

	/* Allocates the table of the constant's scalars. */
	scalars = kern_calloc(components, sizeof(*scalars));
	if (scalars == NULL)
		return ENOMEM;

	/* Gathers the scalars, materializing each constant on its first use. */
	filled = 0U;
	error = drv_gpu_spirv_flatten_constant(parser,
					       constant,
					       scalars,
					       components,
					       &filled,
					       0U);
	if (error == 0 && filled != components)
		error = ENOTSUP;

	/* Stores them as one value of the pointee's size. */
	if (error == 0) {
		error = drv_gpu_spirv_lower_store_local(parser,
							pointer,
							variable,
							scalars,
							components,
							opcode,
							offset);
	}

	/* The table is only needed while the store is lowered. */
	kern_free(scalars);

	/* Reports why the constant could not be stored. */
	if (error != 0)
		return error;

	/* Succeeded: the local holds the constant. */
	return 0;
}

/*
 * Appends the scalars of the constant `id` -- a scalar constant (an
 * undefined or null vector's every component), a composite constant whose
 * constituents are taken in order, or a null aggregate's zeros -- to the
 * `capacity` entries of `scalars` from `*filled` on.
 */
static int
drv_gpu_spirv_flatten_constant(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t *scalars,
	uint32_t capacity,
	uint32_t *filled,
	uint32_t depth)
{
	struct drv_gpu_spirv_id *record;
	uint32_t comp[MAX_COMPONENTS];
	uint32_t count;
	uint32_t index;
	int error;

	/* Refuses a constant nested deeper than a type may be. */
	if (depth > MAX_TYPE_DEPTH)
		return ENOTSUP;

	/* Resolves the constant. */
	record = drv_gpu_spirv_id(parser, id);
	if (record == NULL)
		return EINVAL;

	/* A composite gives its constituents' scalars in order. */
	if (record->kind == ID_CONSTANT_COMPOSITE) {
		for (index = 0U; index < record->count; index++) {
			error = drv_gpu_spirv_flatten_constant(
			    parser,
			    record->members[index].type,
			    scalars,
			    capacity,
			    filled,
			    depth + 1U);
			if (error != 0)
				return error;
		}

		/* Succeeded: every constituent is gathered. */
		return 0;
	}

	/* A null aggregate gives the zeros of its type. */
	if (record->kind == ID_CONSTANT_NULL) {
		error = drv_gpu_spirv_null_scalars(parser,
						   record->type,
						   scalars,
						   capacity,
						   filled,
						   depth);
		if (error != 0)
			return error;

		/* Succeeded: every zero is gathered. */
		return 0;
	}

	/* Anything else must be a scalar constant. */
	if (record->kind != ID_CONSTANT)
		return ENOTSUP;
	count = drv_gpu_spirv_operand_wide(parser, id, comp);
	if (count == 0U || count > capacity - *filled)
		return ENOTSUP;

	/* Appends its scalars (several only for an undefined or null vector). */
	for (index = 0U; index < count; index++)
		scalars[*filled + index] = comp[index];
	*filled += count;

	/* Succeeded: the scalars are gathered. */
	return 0;
}

/*
 * Lowers a store to a local, which only remembers which scalars it now
 * holds.  Under the block's predicate a scalar is the new one where the
 * predicate holds and the old one elsewhere (a scalar never stored has no
 * old one to keep).  Under run-time indices each part they may pick takes
 * the new scalars where the indices name it and keeps its own elsewhere; a
 * scalar never stored then starts as zero bits, which no channel reads
 * before it stores it.
 */
static int
drv_gpu_spirv_lower_store_local(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *pointer,
	const struct drv_gpu_spirv_id *variable,
	const uint32_t *scalars,
	uint32_t components,
	uint32_t opcode,
	uint32_t offset)
{
	struct drv_gpu_spirv_choice choice;
	uint32_t *slot;
	uint32_t first;
	uint32_t index;
	uint32_t hit;
	uint32_t old;
	uint32_t value;
	uint32_t place;
	uint32_t at;
	int error;
	int more;

	/* The first scalar the pointer addresses. */
	first = 0U;
	if (pointer->component >= 0)
		first = (uint32_t)pointer->component;

	/* Without a run-time index the one run of scalars takes the new ones. */
	if (pointer->steps == 0U) {
		for (index = 0U; index < components; index++) {
			slot = drv_gpu_spirv_variable_slot(parser,
							   variable,
							   first + index);
			if (slot == NULL)
				return EINVAL;
			value = scalars[index];
			if (*slot != NO_VALUE) {
				value = drv_gpu_spirv_predicated_value(parser,
								       value,
								       *slot);
			}

			/* Publishes the latest scalar definition for this local component. */
			*slot = value;
		}

		/* Succeeded: the local holds the stored scalars. */
		return 0;
	}

	/* Compares each index with every number it may be, 0 included. */
	error = drv_gpu_spirv_choice_open(parser, pointer, &choice, 1, opcode, offset);
	if (error != 0)
		return error;

	/* Each part takes the new scalars on the channels whose indices name it. */
	do {
		/* The channels whose indices name this part, and where it starts. */
		hit = drv_gpu_spirv_choice_hit(parser, &choice);
		place = drv_gpu_spirv_choice_place(&choice);

		/* Each stored scalar of the part. */
		for (index = 0U; index < components; index++) {
			/* The scalar's place in the local. */
			at = first;
			error = drv_gpu_spirv_offset_add(&at, (uint64_t)place + index);
			if (error != 0) {
				drv_gpu_spirv_choice_close(&choice);
				return error;
			}

			/* What the local holds there, zero bits if never stored. */
			slot = drv_gpu_spirv_variable_slot(parser, variable, at);
			if (slot == NULL) {
				drv_gpu_spirv_choice_close(&choice);
				return EINVAL;
			}
			old = *slot;
			if (old == NO_VALUE) {
				old = drv_gpu_spirv_shared_constant(
				    parser,
				    &parser->zero_value,
				    DRV_GPU_IR_CONST,
				    FLOAT_ZERO_BITS);
			}

			/* Merges the new local value with the value on the other channels. */
			*slot = drv_gpu_spirv_select_value(parser,
							   hit,
							   scalars[index],
							   old);
		}

		/* The next part. */
		more = drv_gpu_spirv_choice_next(&choice);
	} while (more != 0);

	/* The comparisons are named by the selections now. */
	drv_gpu_spirv_choice_close(&choice);

	/* Succeeded: the local holds the stored scalars. */
	return 0;
}

/*
 * Lowers a store to an output: one output write to each scalar, at the
 * location and component of its interface slot -- a located output's own,
 * or the Position or the PointSize builtin of an output block or of a
 * builtin variable (a geometry shader's Position, Layer or PrimitiveId:
 * drv_gpu_spirv_geometry_output()).  Under the block's predicate a slot keeps
 * what it held where the predicate is false: the last value stored, or the
 * zero every output starts as.  Under run-time indices every slot they may
 * pick is written: the new value on the channels whose indices name it, what
 * it held on the others.
 */
static int
drv_gpu_spirv_lower_store_output(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *pointer,
	const struct drv_gpu_spirv_id *variable,
	const uint32_t *scalars,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *type;
	const struct drv_gpu_spirv_member *member;
	struct drv_gpu_spirv_choice choice;
	uint32_t map[MAX_COMPONENTS];
	uint32_t map_count;
	uint32_t *slot;
	uint32_t first;
	uint32_t previous;
	uint32_t value;
	uint32_t builtin;
	uint32_t builtin_location;
	uint32_t index;
	uint32_t hit;
	uint32_t place;
	uint32_t at;
	int is_builtin;
	int more;

	/* The first interface slot the pointer addresses. */
	first = 0U;
	if (pointer->component >= 0)
		first = (uint32_t)pointer->component;

	/*
	 * An output that is not located is written only through its Position or
	 * PointSize builtin.
	 */
	builtin = 0U;
	builtin_location = DRV_GPU_IR_LOCATION_POSITION;
	is_builtin = 0;
	if (pointer->ptr_kind == PTR_OUTPUT_BLOCK) {
		/*
		 * The builtin is on the variable, or on the member the chain
		 * selected.
		 */
		type = drv_gpu_spirv_id(parser, variable->pointee);
		if (variable->has_builtin != 0U) {
			builtin = variable->builtin;
			is_builtin = 1;
		} else if (pointer->member >= 0 && type != NULL &&
			   type->kind == ID_TYPE_STRUCT) {
			/* The member the chain selected, when it is a builtin. */
			member = drv_gpu_spirv_member_of(type,
							 (uint32_t)pointer->member);
			if (member->builtin != 0U) {
				builtin = member->builtin - 1U;
				is_builtin = 1;
			}
		}

		/* An unlocated plain output is refused. */
		if (is_builtin == 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "store to an output that is neither located nor a "
			    "built-in");
			return error;
		}

		/*
		 * A geometry shader has builtins of its own; elsewhere any but
		 * Position and PointSize is refused.
		 */
		if (parser->ir->stage == DRV_GPU_STAGE_GEOMETRY) {
			error = drv_gpu_spirv_geometry_output(parser,
							      builtin,
							      &builtin_location,
							      opcode,
							      offset);
			if (error != 0)
				return error;
		} else if (builtin == BUILTIN_POSITION) {
			builtin_location = DRV_GPU_IR_LOCATION_POSITION;
		} else if (builtin == BUILTIN_POINT_SIZE) {
			builtin_location = DRV_GPU_IR_LOCATION_POINT_SIZE;
		} else if (builtin == BUILTIN_FRAG_DEPTH &&
			   parser->ir->stage == DRV_GPU_STAGE_FRAGMENT &&
			   (parser->features & DRV_GPU_SPIRV_FEATURE_FRAG_DEPTH) != 0U) {
			builtin_location = DRV_GPU_IR_LOCATION_FRAG_DEPTH;
		} else if (builtin == BUILTIN_SAMPLE_MASK &&
			   parser->ir->stage == DRV_GPU_STAGE_FRAGMENT &&
			   (parser->features & DRV_GPU_SPIRV_FEATURE_SAMPLE_MASK) != 0U) {
			builtin_location = DRV_GPU_IR_LOCATION_SAMPLE_MASK;
		} else if (builtin == BUILTIN_FRAG_STENCIL_REF &&
			   parser->ir->stage == DRV_GPU_STAGE_FRAGMENT &&
			   (parser->features & DRV_GPU_SPIRV_FEATURE_STENCIL_EXPORT) != 0U) {
			builtin_location = DRV_GPU_IR_LOCATION_FRAG_STENCIL;
		} else {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "store to an output that is neither located nor "
			    "the Position or PointSize builtin");
			return error;
		}
	}

	/* Finds the interface slot of each scalar stored. */
	map_count = 0U;
	error = drv_gpu_spirv_io_map(parser,
				     pointer->pointee,
				     0U,
				     first,
				     map,
				     &map_count,
				     MAX_COMPONENTS);
	if (error != 0 || map_count != count) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "store to an output of something "
					     "that is not made of scalars");
		return error;
	}

	/*
	 * A second colour (Index 1) is a fragment shader's, of Location 0, four
	 * components at most (Vulkan: attachment 0 alone).
	 */
	if (variable->index != 0U) {
		if (parser->ir->stage != DRV_GPU_STAGE_FRAGMENT ||
		    variable->location != 0U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "Index 1 output other than a fragment shader's "
			    "Location 0");
			return error;
		}

		/* Merges every component of the local store under the block predicate. */
		for (index = 0U; index < count; index++) {
			if (map[index] >= 4U) {
				/*
				 * Records the unsupported instruction in the
				 * caller's diagnostic.
				 */
				error = drv_gpu_spirv_refuse(
				    parser,
				    opcode,
				    offset,
				    "Index 1 output of more than one location");
				return error;
			}
		}
	}

	/* Without a run-time index, emits one output write to each scalar. */
	if (pointer->steps == 0U) {
		for (index = 0U; index < count; index++) {
			slot =
			    drv_gpu_spirv_variable_slot(parser, variable, map[index]);
			if (slot == NULL)
				return EINVAL;

			/*
			 * Under a predicate the slot keeps what it held where the
			 * predicate is false.
			 */
			value = scalars[index];
			if (parser->predicate != PREDICATE_ALWAYS) {
				previous = *slot;
				if (previous == NO_VALUE) {
					previous = drv_gpu_spirv_shared_constant(
					    parser,
					    &parser->zero_value,
					    DRV_GPU_IR_CONST,
					    FLOAT_ZERO_BITS);
				}

				/* Attaches the active-channel guard to this storage write. */
				value = drv_gpu_spirv_predicated_value(parser,
								       value,
								       previous);
			}

			/* Writes the scalar to its slot. */
			error = drv_gpu_spirv_output_slot(parser, variable, map[index], value, is_builtin, builtin_location);
			if (error != 0)
				return error;
		}

		/* Succeeded: the output is written. */
		return 0;
	}

	/* Compares each index with every number it may be, 0 included. */
	error = drv_gpu_spirv_choice_open(parser, pointer, &choice, 1, opcode, offset);
	if (error != 0)
		return error;

	/*
	 * Each part takes the new scalars on the channels whose indices name it
	 * (the block's predicate is in them) and keeps its own elsewhere.
	 */
	do {
		/* The channels whose indices name this part, and where it starts. */
		hit = drv_gpu_spirv_choice_hit(parser, &choice);
		place = drv_gpu_spirv_choice_place(&choice);

		/* Each stored scalar of the part. */
		for (index = 0U; index < count; index++) {
			/* The scalar's slot. */
			at = map[index];
			error = drv_gpu_spirv_offset_add(&at, place);
			if (error != 0) {
				drv_gpu_spirv_choice_close(&choice);
				return error;
			}

			/* A second colour (Index 1) stays within its one location. */
			if (variable->index != 0U && at >= 4U) {
				drv_gpu_spirv_choice_close(&choice);

				/*
				 * Records the unsupported instruction in the
				 * caller's diagnostic.
				 */
				error = drv_gpu_spirv_refuse(
				    parser,
				    opcode,
				    offset,
				    "Index 1 output of more than one location");
				return error;
			}

			/* What the slot holds, zero bits if never stored. */
			slot = drv_gpu_spirv_variable_slot(parser, variable, at);
			if (slot == NULL) {
				drv_gpu_spirv_choice_close(&choice);
				return EINVAL;
			}
			previous = *slot;
			if (previous == NO_VALUE) {
				previous = drv_gpu_spirv_shared_constant(
				    parser,
				    &parser->zero_value,
				    DRV_GPU_IR_CONST,
				    FLOAT_ZERO_BITS);
			}

			/* Writes the slot: the new scalar on the channels that name the part. */
			value = drv_gpu_spirv_select_value(parser,
							   hit,
							   scalars[index],
							   previous);
			error = drv_gpu_spirv_output_slot(parser, variable, at, value, is_builtin, builtin_location);
			if (error != 0) {
				drv_gpu_spirv_choice_close(&choice);
				return error;
			}
		}

		/* The next part. */
		more = drv_gpu_spirv_choice_next(&choice);
	} while (more != 0);

	/* The comparisons are named by the selections now. */
	drv_gpu_spirv_choice_close(&choice);

	/* Succeeded: the output is written. */
	return 0;
}

/*
 * Makes `value` what one interface slot of an output holds and emits its
 * write: to the builtin's own location (is_builtin), a second colour's, or
 * the slot's location and component.  Returns EINVAL for a slot past the
 * variable.
 */
static int
drv_gpu_spirv_output_slot(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *variable,
	uint32_t slot_index,
	uint32_t value,
	int is_builtin,
	uint32_t builtin_location)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t *slot;

	/* The slot holds what the output now has. */
	slot = drv_gpu_spirv_variable_slot(parser, variable, slot_index);
	if (slot == NULL)
		return EINVAL;
	*slot = value;

	/* Writes the scalar. */
	inst = drv_gpu_spirv_emit(parser,
				  DRV_GPU_IR_STORE_OUTPUT,
				  0U,
				  value,
				  0U);
	if (inst == NULL)
		return 0;

	/*
	 * The builtins are written to their own locations, a scalar one at
	 * component 0; a located output to its slot's.
	 */
	if (is_builtin != 0 &&
	    builtin_location == DRV_GPU_IR_LOCATION_POSITION) {
		inst->location = DRV_GPU_IR_LOCATION_POSITION;
		inst->component = slot_index % 4U;
	} else if (is_builtin != 0) {
		inst->location = builtin_location;
		inst->component = 0U;
	} else if (variable->index != 0U) {
		/*
		 * The second colour (Index 1) of Location 0: a fragment
		 * shader's dual-source write.
		 */
		inst->location = DRV_GPU_IR_LOCATION_SECOND_COLOR;
		inst->component = slot_index % 4U;
	} else {
		inst->location = variable->location + slot_index / 4U;
		inst->component = slot_index % 4U;
	}

	/* Succeeded: the scalar is written. */
	return 0;
}

/* Lowers per-component OpFAdd, OpFSub and OpFMul. */
static int
drv_gpu_spirv_lower_arithmetic(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	enum drv_gpu_shader_ir_op op;
	uint32_t left[4];
	uint32_t right[4];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t components;
	uint32_t index;

	/* The instruction must carry both operands. */
	if (count < 5U)
		return EINVAL;

	/* Resolves both operands; either may emit a constant. */
	left_count = drv_gpu_spirv_operand(parser, word[3], left);
	right_count = drv_gpu_spirv_operand(parser, word[4], right);

	/*
	 * Both operands and the result must be float scalars or vectors of one
	 * size.
	 */
	if (left_count == 0U || left_count != right_count) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "arithmetic on operands that are not "
					 "float scalars / vectors of one size");
		return error;
	}

	/* Resolves the floating result shape required by the arithmetic operation. */
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (left_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "arithmetic on operands that are not "
					 "float scalars / vectors of one size");
		return error;
	}

	/* Declares the result as fresh scalars. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], left_count, 1);
	if (record == NULL)
		return EINVAL;

	/* Chooses the IR operation of the SPIR-V one. */
	if (opcode == OP_FADD) {
		op = DRV_GPU_IR_FADD;
	} else if (opcode == OP_FSUB) {
		op = DRV_GPU_IR_FSUB;
	} else {
		op = DRV_GPU_IR_FMUL;
	}

	/* Emits one operation per component. */
	for (index = 0U; index < left_count; index++) {
		(void)drv_gpu_spirv_emit(parser,
					 op,
					 record->comp[index],
					 left[index],
					 right[index]);
	}

	/* Succeeded: the arithmetic is lowered. */
	return 0;
}

/*
 * Lowers the two-operand integer instructions per component: add,
 * subtract, multiply, the divisions and remainders, the shifts and the
 * bitwise operations.
 */
static int
drv_gpu_spirv_lower_integer(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t left[4];
	uint32_t right[4];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t components;
	uint32_t left_integers;
	uint32_t right_integers;
	uint32_t width;
	uint32_t left_width;
	uint32_t right_width;
	uint32_t index;
	int shift;

	/* The instruction must carry both operands. */
	if (count != 5U)
		return EINVAL;

	/* Resolves both operands; either may emit a constant. */
	left_count = drv_gpu_spirv_operand(parser, word[3], left);
	right_count = drv_gpu_spirv_operand(parser, word[4], right);

	/*
	 * The operands and the result must be integer scalars or vectors of one
	 * size.
	 */
	components = drv_gpu_spirv_int_components(parser, word[1]);
	left_integers = drv_gpu_spirv_operand_int_components(parser, word[3]);
	right_integers = drv_gpu_spirv_operand_int_components(parser, word[4]);
	if (components == 0U ||
	    left_count != components ||
	    right_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "integer operation on operands that are not integer "
		    "scalars / vectors of the result's size");
		return error;
	}

	/* Refuses integer operands whose component counts differ from the result. */
	if (left_integers != components || right_integers != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "integer operation on operands that are not integer "
		    "scalars / vectors of the result's size");
		return error;
	}

	/*
	 * The widths: a shift's base is the result's and its count
	 * any; the other operations' operands are all of the result's.
	 */
	width = drv_gpu_spirv_int_width(parser, word[1]);
	left_width = drv_gpu_spirv_operand_int_width(parser, word[3]);
	right_width = drv_gpu_spirv_operand_int_width(parser, word[4]);
	shift = 0;
	if (opcode == OP_SHIFT_LEFT_LOGICAL ||
	    opcode == OP_SHIFT_RIGHT_LOGICAL ||
	    opcode == OP_SHIFT_RIGHT_ARITHMETIC)
		shift = 1;
	if (left_width != width ||
	    (!shift &&
	    right_width != width)) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "integer operation on operands of another width");
		return error;
	}

	/*
	 * A 16-bit operand made whole where its high half would change the
	 * result (a shift count is used & 31).
	 */
	for (index = 0U; index < components && width == 16U; index++) {
		if (opcode == OP_SDIV ||
		    opcode == OP_SREM ||
		    opcode == OP_SMOD) {
			left[index] = drv_gpu_spirv_extend16(parser,
							     left[index],
							     width,
							     1);
			right[index] = drv_gpu_spirv_extend16(parser,
							      right[index],
							      width,
							      1);
		} else if (opcode == OP_UDIV || opcode == OP_UMOD) {
			left[index] = drv_gpu_spirv_extend16(parser,
							     left[index],
							     width,
							     0);
			right[index] = drv_gpu_spirv_extend16(parser,
							      right[index],
							      width,
							      0);
		} else if (opcode == OP_SHIFT_RIGHT_ARITHMETIC) {
			left[index] = drv_gpu_spirv_extend16(parser,
							     left[index],
							     width,
							     1);
		} else if (opcode == OP_SHIFT_RIGHT_LOGICAL) {
			left[index] = drv_gpu_spirv_extend16(parser,
							     left[index],
							     width,
							     0);
		}
	}

	/*
	 * Declares the result; its scalars are named by the lowering of each
	 * component.
	 */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* Lowers each component on its own. */
	for (index = 0U; index < components; index++) {
		record->comp[index] =
		    drv_gpu_spirv_lower_integer_component(parser,
							  opcode,
							  left[index],
							  right[index]);
	}

	/* Succeeded: the integer operation is lowered. */
	return 0;
}

/*
 * Lowers one component of a two-operand integer instruction and returns
 * the IR value of the result.
 *
 * The divisions and remainders are the hardware's (see
 * the selected backend's integer lowering): OpSDiv is IDIV, OpSRem IREM, OpUDiv
 * UDIV and OpUMod UMOD.  OpSMod is the remainder moved to the divisor's sign as
 * Mesa lowers imod on Gen12.0 (brw_fs_nir.cpp): where the remainder is not zero
 * and the operands' signs differ (their exclusive or is negative), the divisor
 * is added to it.
 */
static uint32_t
drv_gpu_spirv_lower_integer_component(
	struct drv_gpu_spirv_parser *parser,
	uint32_t opcode,
	uint32_t left,
	uint32_t right)
{
	uint32_t emitted_scalar;
	uint32_t zero;
	uint32_t remainder;
	uint32_t nonzero;
	uint32_t signs;
	uint32_t different;
	uint32_t moves;
	uint32_t moved;

	/* The operations the IR has as they are. */
	switch (opcode) {
	case OP_IADD:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_IADD,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_ISUB:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_ISUB,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_IMUL:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_IMUL,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_UDIV:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_UDIV,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_UMOD:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_UMOD,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_SDIV:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_IDIV,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_SREM:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_IREM,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_SHIFT_RIGHT_LOGICAL:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_SHR,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_SHIFT_RIGHT_ARITHMETIC:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_ASR,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_SHIFT_LEFT_LOGICAL:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_SHL,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_BITWISE_OR:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_IOR,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_BITWISE_XOR:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_IXOR,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_BITWISE_AND:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_IAND,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	default:
		break;
	}

	/* OpSMod: the signed remainder, which has the dividend's sign. */
	remainder =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IREM, left, right);

	/* It moves where it is not zero and the operands' signs differ. */
	zero = drv_gpu_spirv_integer_constant(parser, 0U);
	nonzero =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_INE, remainder, zero);
	signs = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IXOR, left, right);
	different =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ILT, signs, zero);
	moves = drv_gpu_spirv_emit_value(parser,
					 DRV_GPU_IR_AND,
					 nonzero,
					 different);
	moved =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_IADD, remainder, right);

	/* Succeeded: the modulus with the divisor's sign. */
	emitted_scalar =
	    drv_gpu_spirv_select_value(parser, moves, moved, remainder);

	/*
	 * Preserves the scalar number while the caller handles a latched
	 * refusal.
	 */
	if (parser->error != 0)
		return emitted_scalar;

	/* Succeeded: reports the generated scalar number. */
	return emitted_scalar;
}

/*
 * Returns the absolute value of an integer whose negativity is already known.
 */
static uint32_t
drv_gpu_spirv_absolute_integer(
	struct drv_gpu_spirv_parser *parser,
	uint32_t value,
	uint32_t negative)
{
	uint32_t emitted_scalar;
	uint32_t negated;

	/* The negation where the value is negative, the value elsewhere. */
	negated = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_INEG, value, 0U);

	/* Succeeded: the magnitude. */
	emitted_scalar =
	    drv_gpu_spirv_select_value(parser, negative, negated, value);

	/*
	 * Preserves the scalar number while the caller handles a latched
	 * refusal.
	 */
	if (parser->error != 0)
		return emitted_scalar;

	/* Succeeded: reports the generated scalar number. */
	return emitted_scalar;
}

/* Lowers OpSNegate and OpNot per component. */
static int
drv_gpu_spirv_lower_integer_unary(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t source_shape;
	uint32_t target_shape;
	int error;
	struct drv_gpu_spirv_id *record;
	enum drv_gpu_shader_ir_op op;
	uint32_t operand[4];
	uint32_t operand_count;
	uint32_t components;
	uint32_t integers;
	uint32_t index;

	/* The instruction must carry its operand. */
	if (count != 4U)
		return EINVAL;

	/* Resolves the operand; it may emit a constant. */
	operand_count = drv_gpu_spirv_operand(parser, word[3], operand);

	/*
	 * The operand and the result must be integer scalars or vectors of one
	 * size.
	 */
	components = drv_gpu_spirv_int_components(parser, word[1]);
	integers = drv_gpu_spirv_operand_int_components(parser, word[3]);
	if (components == 0U ||
	    operand_count != components ||
	    integers != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "integer operation on an operand that is not an integer "
		    "scalar / vector of the result's size");
		return error;
	}

	/* Resolves the declared operand shape before comparing it. */
	source_shape = drv_gpu_spirv_operand_int_width(parser, word[3]);
	/* Resolves the declared operand shape before comparing it. */
	target_shape = drv_gpu_spirv_int_width(parser, word[1]);

	/* Requires the shape accepted by this lowering operation. */
	if (source_shape != target_shape) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "integer operation on an operand of another width");
		return error;
	}

	/* Declares the result as fresh scalars. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 1);
	if (record == NULL)
		return EINVAL;

	/*
	 * A negation or a complement (the low 16 bits of a 16-bit one are right
	 * whatever its high half).
	 */
	if (opcode == OP_SNEGATE) {
		op = DRV_GPU_IR_INEG;
	} else {
		op = DRV_GPU_IR_INOT;
	}

	/* Emits one operation per component. */
	for (index = 0U; index < components; index++) {
		(void)drv_gpu_spirv_emit(parser,
					 op,
					 record->comp[index],
					 operand[index],
					 0U);
	}

	/* Succeeded: the operation is lowered. */
	return 0;
}

/*
 * Lowers the conversions between floats and signed or unsigned integers per
 * component.
 */
static int
drv_gpu_spirv_lower_convert(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t source_shape;
	int error;
	struct drv_gpu_spirv_id *record;
	enum drv_gpu_shader_ir_op op;
	uint32_t operand[4];
	uint32_t operand_count;
	uint32_t components;
	uint32_t width;
	uint32_t index;

	/* The instruction must carry its operand. */
	if (count != 4U)
		return EINVAL;

	/* Resolves the operand; it may emit a constant. */
	operand_count = drv_gpu_spirv_operand(parser, word[3], operand);

	/*
	 * A float result from an integer, or an integer result from a float, of
	 * one size.
	 */
	if (opcode == OP_CONVERT_S_TO_F || opcode == OP_CONVERT_U_TO_F) {
		components = drv_gpu_spirv_float_components(parser, word[1]);
		/* Resolves the declared operand shape before comparing it. */
		source_shape =
		    drv_gpu_spirv_operand_int_components(parser, word[3]);

		/* Requires the shape accepted by this lowering operation. */
		if (source_shape != operand_count) {
			components = 0U;
		}
	} else {
		components = drv_gpu_spirv_int_components(parser, word[1]);
		/* Resolves the declared operand shape before comparing it. */
		source_shape =
		    drv_gpu_spirv_operand_float_components(parser, word[3]);

		/* Requires the shape accepted by this lowering operation. */
		if (source_shape != operand_count) {
			components = 0U;
		}
	}

	/* The operand and the result must be integers or floats of one size. */
	if (components == 0U || operand_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "conversion between operands of other kinds or sizes");
		return error;
	}

	/* Declares the result as fresh scalars. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 1);
	if (record == NULL)
		return EINVAL;

	/* Chooses the conversion. */
	if (opcode == OP_CONVERT_F_TO_U) {
		op = DRV_GPU_IR_F2U;
	} else if (opcode == OP_CONVERT_F_TO_S) {
		op = DRV_GPU_IR_F2I;
	} else if (opcode == OP_CONVERT_S_TO_F) {
		op = DRV_GPU_IR_I2F;
	} else {
		op = DRV_GPU_IR_U2F;
	}

	/*
	 * A 16-bit integer converted to a float is made whole first, by the
	 * conversion's signedness.
	 */
	width = 0U;
	if (opcode == OP_CONVERT_S_TO_F || opcode == OP_CONVERT_U_TO_F)
		width = drv_gpu_spirv_operand_int_width(parser, word[3]);
	for (index = 0U; index < components && width == 16U; index++) {
		operand[index] =
		    drv_gpu_spirv_extend16(parser,
					   operand[index],
					   width,
					   opcode == OP_CONVERT_S_TO_F);
	}

	/*
	 * Emits one conversion per component (to a 16-bit integer, the 32-bit
	 * one's low half: SPIR-V leaves a value out of range undefined).
	 */
	for (index = 0U; index < components; index++) {
		(void)drv_gpu_spirv_emit(parser,
					 op,
					 record->comp[index],
					 operand[index],
					 0U);
	}

	/* Succeeded: the conversion is lowered. */
	return 0;
}

/*
 * Lowers OpSConvert and OpUConvert between 16-bit and 32-bit integers: to
 * 32 bits the 16-bit value made whole, sign extended or zero extended; to
 * 16 bits the 32-bit value as it is (its low half is the
 * result).  The widths must differ (the SPIR-V rule).
 */
static int
drv_gpu_spirv_lower_width_convert(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t source_shape;
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t operand[4];
	uint32_t operand_count;
	uint32_t components;
	uint32_t width;
	uint32_t from;
	uint32_t index;

	/* The instruction must carry its operand. */
	if (count != 4U)
		return EINVAL;
	operand_count = drv_gpu_spirv_operand(parser, word[3], operand);

	/* Integers of one size, of two widths. */
	components = drv_gpu_spirv_int_components(parser, word[1]);
	if (components == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "width conversion between operands of "
					 "other kinds or sizes");
		return error;
	}

	/* Refuses the next incompatible part of this instruction. */
	if (operand_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "width conversion between operands of "
					 "other kinds or sizes");
		return error;
	}

	/* Refuses the next incompatible part of this instruction. */
	/* Resolves the declared operand shape before comparing it. */
	source_shape = drv_gpu_spirv_operand_int_components(parser, word[3]);

	/* Requires the shape accepted by this lowering operation. */
	if (source_shape != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "width conversion between operands of "
					 "other kinds or sizes");
		return error;
	}

	/* Resolves the source and destination integer widths independently. */
	width = drv_gpu_spirv_int_width(parser, word[1]);
	from = drv_gpu_spirv_operand_int_width(parser, word[3]);
	if (width == from)
		return EINVAL;

	/*
	 * Declares the result: named scalars, the operand's or its extension.
	 */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* Succeeded: each component, made whole when it widens. */
	for (index = 0U; index < components; index++) {
		record->comp[index] =
		    drv_gpu_spirv_extend16(parser,
					   operand[index],
					   from,
					   opcode == OP_S_CONVERT);
	}

	/* Succeeded: every component has the requested width conversion. */
	return 0;
}

/*
 * Lowers OpBitcast between 32-bit floats and integers of one size: no IR,
 * the result names the operand's scalars, whose bits it reads as they are.
 */
static int
drv_gpu_spirv_lower_bitcast(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t declared_width;
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t operand[4];
	uint32_t operand_count;
	uint32_t components;
	uint32_t booleans;
	uint32_t width;
	uint32_t from;
	uint32_t sixteen;
	uint32_t low;
	uint32_t high;
	uint32_t index;

	/* The instruction must carry its operand. */
	if (count != 4U)
		return EINVAL;

	/* Resolves the operand; it may emit a constant. */
	operand_count = drv_gpu_spirv_operand(parser, word[3], operand);

	/*
	 * A float or integer scalar or vector of the operand's bits; a Boolean
	 * has none.  A 16-bit integer's vector casts to or from 32-bit scalars
	 * of the same bits, component 0 the low half.
	 */
	components = drv_gpu_spirv_value_components(parser, word[1]);
	booleans = drv_gpu_spirv_bool_components(parser, word[1]);
	/*
	 * Reads the width before selecting the matching scalar representation.
	 */
	declared_width = drv_gpu_spirv_int_width(parser, word[1]);
	if (declared_width == 16U) {
		width = 16U;
	} else {
		width = 32U;
	}

	/*
	 * Reads the width before selecting the matching scalar representation.
	 */
	declared_width = drv_gpu_spirv_operand_int_width(parser, word[3]);
	if (declared_width == 16U) {
		from = 16U;
	} else {
		from = 32U;
	}

	/* Refuses a Boolean or component count incompatible with this bitcast. */
	if (components == 0U ||
	    booleans != 0U ||
	    operand_count == 0U ||
	    components * width != operand_count * from) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "bitcast that is not between scalars "
					 "/ vectors of the same bits");
		return error;
	}

	/*
	 * Declares the result: the operand's scalars renamed, or packed and
	 * unpacked.
	 */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;
	for (index = 0U; index < components; index++) {
		if (width == from) {
			record->comp[index] = operand[index];
		} else if (width == 32U) {
			/*
			 * Two 16-bit halves into one: the low one alone, the
			 * high one shifted up.
			 */
			sixteen =
			    drv_gpu_spirv_shared_constant(parser,
							  &parser->int_16_value,
							  DRV_GPU_IR_ICONST,
							  16U);
			low = drv_gpu_spirv_extend16(parser,
						     operand[2U * index],
						     16U,
						     0);
			high =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_SHL,
						     operand[2U * index + 1U],
						     sixteen);
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_IOR,
						     low,
						     high);
		} else if ((index & 1U) == 0U) {
			/*
			 * The low half: the value itself, its high half left
			 * undefined.
			 */
			record->comp[index] = operand[index / 2U];
		} else {
			/* The high half, shifted down. */
			sixteen =
			    drv_gpu_spirv_shared_constant(parser,
							  &parser->int_16_value,
							  DRV_GPU_IR_ICONST,
							  16U);
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_SHR,
						     operand[index / 2U],
						     sixteen);
		}
	}

	/* Succeeded: the bits are renamed or moved. */
	return 0;
}

/*
 * Lowers OpFMod and OpFRem per component as Mesa's nir_lower_fmod does:
 * x - y * floor(x / y) and x - y * trunc(x / y), the division as the
 * multiplication by the reciprocal OpFDiv lowers to.
 */
static int
drv_gpu_spirv_lower_float_remainder(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t left[4];
	uint32_t right[4];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t components;
	uint32_t reciprocal;
	uint32_t quotient;
	uint32_t rounded;
	uint32_t product;
	uint32_t index;

	/* The instruction must carry both operands. */
	if (count != 5U)
		return EINVAL;

	/* Resolves both operands; either may emit a constant. */
	left_count = drv_gpu_spirv_operand(parser, word[3], left);
	right_count = drv_gpu_spirv_operand(parser, word[4], right);

	/*
	 * Both operands and the result must be float scalars or vectors of one
	 * size.
	 */
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (components == 0U ||
	    left_count != components ||
	    right_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "remainder of operands that are not "
					 "float scalars / vectors of one size");
		return error;
	}

	/* Declares the result; its scalars are the differences. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/*
	 * x - y * round(x / y), rounding down for FMod and toward zero for
	 * FRem.
	 */
	for (index = 0U; index < components; index++) {
		reciprocal = drv_gpu_spirv_emit_value(parser,
						      DRV_GPU_IR_RCP,
						      right[index],
						      0U);
		quotient = drv_gpu_spirv_emit_value(parser,
						    DRV_GPU_IR_FMUL,
						    left[index],
						    reciprocal);
		if (opcode == OP_FMOD) {
			rounded = drv_gpu_spirv_emit_value(parser,
							   DRV_GPU_IR_FLOOR,
							   quotient,
							   0U);
		} else {
			rounded = drv_gpu_spirv_emit_value(parser,
							   DRV_GPU_IR_FTRUNC,
							   quotient,
							   0U);
		}

		/*
		 * The remainder is the dividend less the divisor times the
		 * rounded quotient.
		 */
		product = drv_gpu_spirv_emit_value(parser,
						   DRV_GPU_IR_FMUL,
						   right[index],
						   rounded);
		record->comp[index] = drv_gpu_spirv_emit_value(parser,
							       DRV_GPU_IR_FSUB,
							       left[index],
							       product);
	}

	/* Succeeded: the remainder is lowered. */
	return 0;
}

/* Lowers OpVectorTimesScalar to one multiply per component. */
static int
drv_gpu_spirv_lower_vector_times_scalar(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t vector[4];
	uint32_t scalar[4];
	uint32_t vector_count;
	uint32_t scalar_count;
	uint32_t components;
	uint32_t index;

	/* The instruction must carry both operands. */
	if (count < 5U)
		return EINVAL;

	/* Resolves the vector and the scalar; either may emit a constant. */
	vector_count = drv_gpu_spirv_operand(parser, word[3], vector);
	scalar_count = drv_gpu_spirv_operand(parser, word[4], scalar);

	/*
	 * The operands must be a float vector and a float scalar, the result
	 * the vector's size.
	 */
	if (vector_count < 2U || scalar_count != 1U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpVectorTimesScalar operands");
		return error;
	}

	/* Resolves the floating shape of the vector-times-scalar result. */
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (vector_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpVectorTimesScalar operands");
		return error;
	}

	/* Declares the result as fresh scalars. */
	record =
	    drv_gpu_spirv_result(parser, word[2], word[1], vector_count, 1);
	if (record == NULL)
		return EINVAL;

	/* Emits one multiply by the scalar per component. */
	for (index = 0U; index < vector_count; index++) {
		(void)drv_gpu_spirv_emit(parser,
					 DRV_GPU_IR_FMUL,
					 record->comp[index],
					 vector[index],
					 scalar[0]);
	}

	/* Succeeded: the product is lowered. */
	return 0;
}

/*
 * Lowers the matrix products: matrix times scalar, vector times matrix,
 * matrix times vector and matrix times matrix, column-major scalars, each
 * sum accumulated in the order of the SPIR-V definition (spirv_to_nir's
 * matrix_multiply adds the column products one after the other).
 */
static int
drv_gpu_spirv_lower_matrix_product(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t left[MAX_COMPONENTS];
	uint32_t right[MAX_COMPONENTS];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t left_columns;
	uint32_t left_rows;
	uint32_t right_columns;
	uint32_t right_rows;
	uint32_t components;
	uint32_t column;
	uint32_t row;
	uint32_t inner;
	uint32_t product;
	uint32_t sum;

	/* The instruction must carry both operands. */
	if (count != 5U)
		return EINVAL;

	/* Resolves both operands and their shapes; a vector is one column. */
	left_count = drv_gpu_spirv_operand_wide(parser, word[3], left);
	right_count = drv_gpu_spirv_operand_wide(parser, word[4], right);
	drv_gpu_spirv_operand_shape(parser, word[3], &left_columns, &left_rows);
	drv_gpu_spirv_operand_shape(parser,
				    word[4],
				    &right_columns,
				    &right_rows);
	components = drv_gpu_spirv_float_components_wide(parser, word[1]);
	if (left_count == 0U ||
	    right_count == 0U ||
	    components == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "matrix product of operands that are not float scalars, "
		    "vectors or matrices");
		return error;
	}

	/* Each operand has every scalar its shape names. */
	if (left_count != left_columns * left_rows ||
	    right_count != right_columns * right_rows) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "matrix product of operands that are not the shape of their types");
		return error;
	}

	/*
	 * Declares the result; its scalars are named by the products and the
	 * sums.
	 */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* A matrix times a scalar: every scalar of the matrix times it. */
	if (opcode == OP_MATRIX_TIMES_SCALAR) {
		if (right_count != 1U || components != left_count) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "OpMatrixTimesScalar operands");
			return error;
		}

		/* Emits the row-vector product one result column at a time. */
		for (column = 0U; column < left_count; column++) {
			record->comp[column] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FMUL,
						     left[column],
						     right[0]);
		}

		/* Succeeded: the row-vector product's result columns are defined. */
		return 0;
	}

	/*
	 * A vector times a matrix: the dot product of the vector with each
	 * column.
	 */
	if (opcode == OP_VECTOR_TIMES_MATRIX) {
		if (left_columns != 1U ||
		    left_rows != right_rows ||
		    components != right_columns) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "OpVectorTimesMatrix operands");
			return error;
		}

		/* Builds each matrix product column from its input scalar components. */
		for (column = 0U; column < right_columns; column++) {
			sum = NO_VALUE;
			for (inner = 0U; inner < right_rows; inner++) {
				product = drv_gpu_spirv_emit_value(
				    parser,
				    DRV_GPU_IR_FMUL,
				    left[inner],
				    right[column * right_rows + inner]);
				if (sum == NO_VALUE) {
					sum = product;
				} else {
					sum = drv_gpu_spirv_emit_value(
					    parser,
					    DRV_GPU_IR_FADD,
					    sum,
					    product);
				}
			}

			/* The column of the product. */
			record->comp[column] = sum;
		}

		/* Succeeded: the vector times the matrix is lowered. */
		return 0;
	}

	/*
	 * A matrix times a vector or a matrix: each column of the result is the
	 * left matrix times a right column.
	 */
	if (left_columns != right_rows ||
	    components != right_columns * left_rows) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "matrix product of operands whose shapes do not agree");
		return error;
	}

	/* Refuses a matrix-times-vector operation with a matrix right operand. */
	if (opcode == OP_MATRIX_TIMES_VECTOR && right_columns != 1U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpMatrixTimesVector operands");
		return error;
	}

	/* Emits the remaining product columns in their scalar layout order. */
	for (column = 0U; column < right_columns; column++) {
		for (row = 0U; row < left_rows; row++) {
			/*
			 * The row of the left matrix times the right column,
			 * the column products added in order.
			 */
			sum = NO_VALUE;
			for (inner = 0U; inner < left_columns; inner++) {
				product = drv_gpu_spirv_emit_value(
				    parser,
				    DRV_GPU_IR_FMUL,
				    left[inner * left_rows + row],
				    right[column * right_rows + inner]);
				if (sum == NO_VALUE) {
					sum = product;
				} else {
					sum = drv_gpu_spirv_emit_value(
					    parser,
					    DRV_GPU_IR_FADD,
					    sum,
					    product);
				}
			}

			/* The element of the product. */
			record->comp[column * left_rows + row] = sum;
		}
	}

	/* Succeeded: the product is lowered. */
	return 0;
}

/*
 * Lowers OpTranspose: no IR, the result names the matrix's scalars row after
 * row.
 */
static int
drv_gpu_spirv_lower_transpose(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t source_shape;
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t matrix[MAX_COMPONENTS];
	uint32_t matrix_count;
	uint32_t columns;
	uint32_t rows;
	uint32_t column;
	uint32_t row;

	/* The instruction must carry the matrix. */
	if (count != 4U)
		return EINVAL;

	/* Resolves the matrix and its shape. */
	matrix_count = drv_gpu_spirv_operand_wide(parser, word[3], matrix);
	drv_gpu_spirv_operand_shape(parser, word[3], &columns, &rows);
	if (matrix_count == 0U ||
	    columns < 2U ||
	    matrix_count != columns * rows) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpTranspose of something that is not a matrix");
		return error;
	}

	/* Resolves the declared operand shape before comparing it. */
	source_shape = drv_gpu_spirv_float_components_wide(parser, word[1]);

	/* Requires the shape accepted by this lowering operation. */
	if (source_shape != matrix_count) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpTranspose of something that is not a matrix");
		return error;
	}

	/*
	 * Declares the result; column r of the result is row r of the matrix.
	 */
	record =
	    drv_gpu_spirv_result(parser, word[2], word[1], matrix_count, 0);
	if (record == NULL)
		return EINVAL;
	for (column = 0U; column < columns; column++) {
		for (row = 0U; row < rows; row++) {
			record->comp[row * columns + column] =
			    matrix[column * rows + row];
		}
	}

	/* Succeeded: the transpose names its scalars. */
	return 0;
}

/*
 * Lowers OpOuterProduct: column c of the result is the first vector times
 * component c of the second, one multiply per scalar (spirv_to_nir builds
 * the same columns).
 */
static int
drv_gpu_spirv_lower_outer_product(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t left[4];
	uint32_t right[4];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t components;
	uint32_t column;
	uint32_t row;

	/* The instruction must carry both vectors. */
	if (count != 5U)
		return EINVAL;

	/* Resolves both vectors; either may emit a constant. */
	left_count = drv_gpu_spirv_operand(parser, word[3], left);
	right_count = drv_gpu_spirv_operand(parser, word[4], right);
	if (left_count < 2U || right_count < 2U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpOuterProduct of operands that are not float vectors");
		return error;
	}

	/*
	 * The result has a column per component of the second vector, a row per
	 * component of the first.
	 */
	components = drv_gpu_spirv_float_components_wide(parser, word[1]);
	if (components != left_count * right_count) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpOuterProduct whose result is not the operands' shape");
		return error;
	}

	/*
	 * Declares the result; its scalars are the products, column after
	 * column.
	 */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;
	for (column = 0U; column < right_count; column++) {
		for (row = 0U; row < left_count; row++) {
			record->comp[column * left_count + row] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FMUL,
						     left[row],
						     right[column]);
		}
	}

	/* Succeeded: the outer product is lowered. */
	return 0;
}

/* Lowers OpFNegate to one negation per component. */
static int
drv_gpu_spirv_lower_negate(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t operand[4];
	uint32_t operand_count;
	uint32_t components;
	uint32_t index;

	/* The instruction must carry its operand. */
	if (count < 4U)
		return EINVAL;

	/* Resolves the operand; it may emit a constant. */
	operand_count = drv_gpu_spirv_operand(parser, word[3], operand);

	/*
	 * The operand and the result must be float scalars or vectors of one
	 * size.
	 */
	if (operand_count == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpFNegate operand");
		return error;
	}

	/* Resolves the scalar or vector shape of the negated result. */
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (operand_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpFNegate operand");
		return error;
	}

	/* Declares the result as fresh scalars. */
	record =
	    drv_gpu_spirv_result(parser, word[2], word[1], operand_count, 1);
	if (record == NULL)
		return EINVAL;

	/* Emits one negation per component. */
	for (index = 0U; index < operand_count; index++) {
		(void)drv_gpu_spirv_emit(parser,
					 DRV_GPU_IR_FNEG,
					 record->comp[index],
					 operand[index],
					 0U);
	}

	/* Succeeded: the negation is lowered. */
	return 0;
}

/* Lowers dot(a, b) = a0*b0 + a1*b1 + ...: multiplies, then a chain of adds. */
static int
drv_gpu_spirv_lower_dot(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t left[4];
	uint32_t right[4];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t components;

	/* The instruction must carry both operands. */
	if (count < 5U)
		return EINVAL;

	/* Resolves both operands; either may emit a constant. */
	left_count = drv_gpu_spirv_operand(parser, word[3], left);
	right_count = drv_gpu_spirv_operand(parser, word[4], right);

	/*
	 * The operands must be float vectors of one size, the result a float
	 * scalar.
	 */
	if (left_count < 2U || left_count != right_count) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpDot operands");
		return error;
	}

	/* Requires the scalar result shape defined for a dot product. */
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (components != 1U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpDot operands");
		return error;
	}

	/* Declares the result; its scalar is the last sum. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], 1U, 0);
	if (record == NULL)
		return EINVAL;
	record->comp[0] =
	    drv_gpu_spirv_dot_value(parser, left, right, left_count);

	/* Succeeded: the dot product is lowered. */
	return 0;
}

/* Returns the dot product of two float vectors: the products added in order. */
static uint32_t
drv_gpu_spirv_dot_value(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *left,
	const uint32_t *right,
	uint32_t components)
{
	uint32_t product;
	uint32_t sum;
	uint32_t index;

	/*
	 * Multiplies each component pair and adds each product to the running
	 * sum.
	 */
	sum = NO_VALUE;
	for (index = 0U; index < components; index++) {
		product = drv_gpu_spirv_emit_value(parser,
						   DRV_GPU_IR_FMUL,
						   left[index],
						   right[index]);

		/*
		 * The first product starts the sum; each later one is added to
		 * it.
		 */
		if (sum == NO_VALUE) {
			sum = product;
		} else {
			sum = drv_gpu_spirv_emit_value(parser,
						       DRV_GPU_IR_FADD,
						       sum,
						       product);
		}
	}

	/* Succeeded: the final sum. */
	return sum;
}

/*
 * Lowers OpCompositeConstruct of a vector, a matrix, an array or a
 * structure: no IR, only naming.  The composite's scalars are its
 * constituents' in order (see drv_gpu_spirv_type_size()); an array or a
 * structure may have up to MAX_VALUE_SCALARS of them.
 */
static int
drv_gpu_spirv_lower_construct(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t *scalars;
	uint32_t constituent_count;
	uint32_t components;
	uint32_t filled;
	uint32_t index;

	/* The instruction must name its type and result. */
	if (count < 3U)
		return EINVAL;

	/*
	 * Only what is made of scalars, no more than a value holds, is
	 * constructed.
	 */
	components = drv_gpu_spirv_aggregate_scalars(parser, word[1]);
	if (components == 0U || components > MAX_VALUE_SCALARS) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "composite that is not made of "
					     "scalars, or larger than a value");
		return error;
	}

	/* Declares the result; its scalars are named by the constituents. */
	record = drv_gpu_spirv_result_wide(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;
	scalars = drv_gpu_spirv_value_scalars(record);

	/*
	 * Names the scalars of each constituent in order, in place; a
	 * constituent that would overfill the composite has no room.
	 */
	filled = 0U;
	for (index = 3U; index < count; index++) {
		constituent_count =
		    drv_gpu_spirv_operand_scalars(parser,
						  word[index],
						  scalars + filled,
						  components - filled);
		if (constituent_count == 0U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error =
			    drv_gpu_spirv_refuse(parser,
						 opcode,
						 offset,
						 "composite constituent that "
						 "is not made of scalars, or "
						 "overfills the composite");
			return error;
		}

		/* Places the next constituent after the scalars already named. */
		filled += constituent_count;
	}

	/* The constituents must fill the composite exactly. */
	if (filled != components)
		return EINVAL;

	/* Succeeded: the composite names its scalars. */
	return 0;
}

/*
 * Lowers OpCompositeExtract: the scalars of the part the indices select,
 * down through members, elements, columns and components -- no IR, only
 * naming.
 */
static int
drv_gpu_spirv_lower_extract(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	uint32_t small[MAX_COMPONENTS];
	uint32_t *composite;
	uint32_t *table;
	uint32_t composite_count;

	/* The instruction must carry the composite and at least one index. */
	if (count < 5U)
		return EINVAL;

	/* Resolves the composite, which may be an array or a structure; it may emit a constant. */
	composite_count = drv_gpu_spirv_operand_aggregate(parser,
							  word[3],
							  small,
							  &composite,
							  &table);
	error = drv_gpu_spirv_extract_part(parser,
					   word,
					   count,
					   composite,
					   composite_count,
					   opcode,
					   offset);
	if (table != NULL)
		kern_free(table);
	return error;
}

/*
 * Names the result of OpCompositeExtract: the part of the composite's
 * `composite_count` scalars the indices select (0 scalars: the composite
 * could not be read).
 */
static int
drv_gpu_spirv_extract_part(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	const uint32_t *composite,
	uint32_t composite_count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t *scalars;
	uint32_t composite_type;
	uint32_t components;
	uint32_t length;
	uint32_t first;
	uint32_t index;

	/* Refuses a composite that is not made of scalars. */
	if (composite_count == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "extract from something that is not made of scalars");
		return error;
	}

	/* Finds the scalars the indices select. */
	composite_type = drv_gpu_spirv_operand_type(parser, word[3]);
	error = drv_gpu_spirv_composite_part(parser,
					     composite_type,
					     word,
					     count,
					     4U,
					     &first,
					     &length,
					     opcode,
					     offset);
	if (error != 0)
		return error;
	if (first > composite_count || length > composite_count - first)
		return EINVAL;

	/* The result must be what the indices select. */
	components = drv_gpu_spirv_aggregate_scalars(parser, word[1]);
	if (components != length) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "extract whose result is not what the indices select");
		return error;
	}

	/* Declares the result as the selected scalars. */
	record = drv_gpu_spirv_result_wide(parser, word[2], word[1], length, 0);
	if (record == NULL)
		return EINVAL;
	scalars = drv_gpu_spirv_value_scalars(record);
	for (index = 0U; index < length; index++)
		scalars[index] = composite[first + index];

	/* Succeeded: the scalars are named. */
	return 0;
}

/*
 * Lowers OpCompositeInsert: the composite's scalars with the part the
 * indices select replaced by the object's -- no IR, only naming.
 */
static int
drv_gpu_spirv_lower_insert(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	uint32_t object_small[MAX_COMPONENTS];
	uint32_t composite_small[MAX_COMPONENTS];
	uint32_t *object;
	uint32_t *composite;
	uint32_t *object_table;
	uint32_t *composite_table;
	uint32_t object_count;
	uint32_t composite_count;

	/*
	 * The instruction must carry the object, the composite and at least one
	 * index.
	 */
	if (count < 6U)
		return EINVAL;

	/*
	 * Resolves the object and the composite, either of which may be an
	 * array or a structure; either may emit a constant.
	 */
	object_count = drv_gpu_spirv_operand_aggregate(parser,
						       word[3],
						       object_small,
						       &object,
						       &object_table);
	composite_count = drv_gpu_spirv_operand_aggregate(parser,
							  word[4],
							  composite_small,
							  &composite,
							  &composite_table);

	/* Names the result, then releases the tables. */
	error = drv_gpu_spirv_insert_part(parser,
					  word,
					  count,
					  object,
					  object_count,
					  composite,
					  composite_count,
					  opcode,
					  offset);
	if (object_table != NULL)
		kern_free(object_table);
	if (composite_table != NULL)
		kern_free(composite_table);
	return error;
}

/*
 * Names the result of OpCompositeInsert: the composite's `composite_count`
 * scalars with the part the indices select replaced by the object's
 * `object_count` (0 scalars: that operand could not be read).
 */
static int
drv_gpu_spirv_insert_part(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	const uint32_t *object,
	uint32_t object_count,
	const uint32_t *composite,
	uint32_t composite_count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t *scalars;
	uint32_t length;
	uint32_t first;
	uint32_t index;

	/* Refuses an object or a composite that is not made of scalars. */
	if (object_count == 0U || composite_count == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "insert of something that is not made of scalars");
		return error;
	}

	/*
	 * Finds the scalars the indices select; the object must fill them
	 * exactly.
	 */
	error = drv_gpu_spirv_composite_part(parser,
					     word[1],
					     word,
					     count,
					     5U,
					     &first,
					     &length,
					     opcode,
					     offset);
	if (error != 0)
		return error;
	if (first > composite_count ||
	    length > composite_count - first ||
	    length != object_count) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "insert of an object that is not the "
					 "size of the part it replaces");
		return error;
	}

	/*
	 * Declares the result as the composite's scalars, the part replaced by
	 * the object's.
	 */
	record =
	    drv_gpu_spirv_result_wide(parser, word[2], word[1], composite_count, 0);
	if (record == NULL)
		return EINVAL;
	scalars = drv_gpu_spirv_value_scalars(record);
	for (index = 0U; index < composite_count; index++)
		scalars[index] = composite[index];
	for (index = 0U; index < length; index++)
		scalars[first + index] = object[index];

	/* Succeeded: the new composite names its scalars. */
	return 0;
}

/*
 * Lowers OpCopyObject of a value: the same scalars under a new id -- no IR,
 * only naming.
 */
static int
drv_gpu_spirv_lower_copy(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t small[MAX_COMPONENTS];
	uint32_t *scalars;
	uint32_t *table;
	uint32_t *named;
	uint32_t scalar_count;
	uint32_t components;
	uint32_t index;

	/* The instruction must carry the operand. */
	if (count != 4U)
		return EINVAL;

	/* Only a value made of scalars, which may be an array or a structure, is copied. */
	scalar_count = drv_gpu_spirv_operand_aggregate(parser,
						       word[3],
						       small,
						       &scalars,
						       &table);
	components = drv_gpu_spirv_aggregate_scalars(parser, word[1]);
	if (scalar_count == 0U || scalar_count != components) {
		if (table != NULL)
			kern_free(table);

		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "copy of something that is not a value made of scalars");
		return error;
	}

	/* Declares the result as the operand's scalars. */
	record =
	    drv_gpu_spirv_result_wide(parser, word[2], word[1], scalar_count, 0);
	if (record == NULL) {
		if (table != NULL)
			kern_free(table);
		return EINVAL;
	}
	named = drv_gpu_spirv_value_scalars(record);
	for (index = 0U; index < scalar_count; index++)
		named[index] = scalars[index];
	if (table != NULL)
		kern_free(table);

	/* Succeeded: the copy names the scalars. */
	return 0;
}

/*
 * Walks the literal indices word[first_index] .. word[count - 1] down a
 * composite type and reports the part they select: its first scalar and how
 * many scalars it has.
 */
static int
drv_gpu_spirv_composite_part(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id,
	const uint32_t *word,
	uint32_t count,
	uint32_t first_index,
	uint32_t *first,
	uint32_t *length,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	uint32_t next_type;
	uint32_t scalar_offset;
	uint32_t io_offset;
	uint32_t index;

	/* Steps down one level to each index. */
	*first = 0U;
	for (index = first_index; index < count; index++) {
		error = drv_gpu_spirv_type_step(parser,
						type_id,
						word[index],
						&next_type,
						&scalar_offset,
						&io_offset,
						opcode,
						offset);
		if (error != 0)
			return error;
		*first += scalar_offset;
		type_id = next_type;
	}

	/* The part is as long as its type. */
	*length = drv_gpu_spirv_aggregate_scalars(parser, type_id);
	if (*length == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "composite part that is not made of scalars");
		return error;
	}

	/* Succeeded: the part is found. */
	return 0;
}

/* Lowers OpVectorShuffle: no IR, only naming. */
static int
drv_gpu_spirv_lower_shuffle(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t left[4];
	uint32_t right[4];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t components;
	uint32_t selector;
	uint32_t index;

	/*
	 * The instruction must carry both vectors and at least one component.
	 */
	if (count < 6U)
		return EINVAL;

	/* Resolves both vectors; either may emit a constant. */
	left_count = drv_gpu_spirv_operand(parser, word[3], left);
	right_count = drv_gpu_spirv_operand(parser, word[4], right);

	/*
	 * Both operands must be vectors and the result as long as the selector
	 * list.
	 */
	if (left_count < 2U || right_count < 2U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpVectorShuffle operands");
		return error;
	}

	/* Resolves the vector shape required by the shuffle result. */
	components = drv_gpu_spirv_value_components(parser, word[1]);
	if (components != count - 5U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpVectorShuffle operands");
		return error;
	}

	/* Declares the result; its scalars are named by the selectors. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], count - 5U, 0);
	if (record == NULL)
		return EINVAL;

	/* Names each selected scalar from the first or the second vector. */
	for (index = 5U; index < count; index++) {
		selector = word[index];
		if (selector == SHUFFLE_UNDEFINED) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "OpVectorShuffle with an undefined component");
			return error;
		}

		/* Refuses a shuffle selector outside the concatenated source vectors. */
		if (selector >= left_count + right_count)
			return EINVAL;

		/* Selectors past the first vector index into the second. */
		if (selector < left_count) {
			record->comp[index - 5U] = left[selector];
		} else {
			record->comp[index - 5U] = right[selector - left_count];
		}
	}

	/* Succeeded: the shuffled vector names its scalars. */
	return 0;
}

/*
 * Lowers a GLSL.std.450 instruction.
 *
 * Per component: Round, RoundEven, Trunc, FAbs, SAbs, FSign, SSign, Floor,
 * Ceil, Fract, Radians,
 * Degrees, Sin, Cos, Tan, Pow, Exp, Log, Exp2, Log2, Sqrt, InverseSqrt,
 * FMin, UMin, SMin, FMax, UMax, SMax, FClamp, UClamp, SClamp, FMix, Step
 * and SmoothStep, each the way Mesa lowers it for Gen12 where Mesa has a
 * lowering (see the component lowering).  On whole vectors: Length,
 * Distance, Cross, Normalize and Reflect.  Any other instruction of the set
 * goes to the math part (spirv-math.inc), which refuses what it does not
 * lower.
 */
static int
drv_gpu_spirv_lower_extended(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t source_shape;
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t operand[3][4];
	uint32_t operand_count[3];
	uint32_t operands;
	uint32_t components;
	uint32_t function;
	uint32_t index;
	uint32_t width;
	int is_signed;
	int integers;

	/* The instruction must carry the set, the number and one operand. */
	if (count < 6U)
		return EINVAL;

	/* The functions of whole vectors have a lowering of their own. */
	function = word[4];
	if (function == GLSL_NORMALIZE ||
	    function == GLSL_LENGTH ||
	    function == GLSL_DISTANCE ||
	    function == GLSL_CROSS ||
	    function == GLSL_REFLECT) {
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_geometric(parser,
						      word,
						      count,
						      opcode,
						      offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;
	}

	/* So do those of whole matrices, and the half-float packing. */
	if (function == GLSL_DETERMINANT || function == GLSL_MATRIX_INVERSE) {
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_matrix_function(parser,
							    word,
							    count,
							    opcode,
							    offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;
	}

	/* Dispatches whole-vector half packing before ordinary extended functions. */
	if (function == GLSL_PACK_HALF_2X16 ||
	    function == GLSL_UNPACK_HALF_2X16) {
		/*
		 * Lowers this instruction while preserving the frontend refusal
		 * report.
		 */
		error = drv_gpu_spirv_lower_half(parser,
						 word,
						 count,
						 opcode,
						 offset);
		if (error != 0)
			return error;

		/*
		 * Succeeded: this instruction has a complete scalar lowering.
		 */
		return 0;
	}

	/*
	 * Counts the operands of each lowered function and notes the integer
	 * ones; any other is refused.
	 */
	integers = 0;
	switch (function) {
	case GLSL_ROUND:
	case GLSL_ROUND_EVEN:
	case GLSL_TRUNC:
	case GLSL_FABS:
	case GLSL_FSIGN:
	case GLSL_FLOOR:
	case GLSL_CEIL:
	case GLSL_FRACT:
	case GLSL_RADIANS:
	case GLSL_DEGREES:
	case GLSL_SIN:
	case GLSL_COS:
	case GLSL_TAN:
	case GLSL_EXP:
	case GLSL_LOG:
	case GLSL_EXP2:
	case GLSL_LOG2:
	case GLSL_SQRT:
	case GLSL_INVERSE_SQRT:
		operands = 1U;
		break;

	case GLSL_SABS:
	case GLSL_SSIGN:
		operands = 1U;
		integers = 1;
		break;

	case GLSL_POW:
	case GLSL_FMIN:
	case GLSL_FMAX:
	case GLSL_STEP:
		operands = 2U;
		break;

	case GLSL_UMIN:
	case GLSL_SMIN:
	case GLSL_UMAX:
	case GLSL_SMAX:
		operands = 2U;
		integers = 1;
		break;

	case GLSL_FCLAMP:
	case GLSL_FMIX:
	case GLSL_SMOOTH_STEP:
		operands = 3U;
		break;

	case GLSL_UCLAMP:
	case GLSL_SCLAMP:
		operands = 3U;
		integers = 1;
		break;

	default:
		/*
		 * The functions of the math part (spirv-math.inc), which
		 * refuses any function no part lowers.
		 */
		error = drv_gpu_spirv_lower_math(parser,
						 word,
						 count,
						 opcode,
						 offset);
		if (error != 0)
			return error;

		/* Succeeded: the math part lowered the function. */
		return 0;
	}

	/* The instruction must carry exactly the function's operands. */
	if (count != 5U + operands)
		return EINVAL;

	/*
	 * The result must be a float (or, for the integer functions, integer)
	 * scalar or vector.
	 */
	if (integers != 0) {
		components = drv_gpu_spirv_int_components(parser, word[1]);
	} else {
		components = drv_gpu_spirv_float_components(parser, word[1]);
	}

	/* A result of another kind is refused. */
	if (components == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "extended instruction operand");
		return error;
	}

	/*
	 * Resolves each operand, which has the result's size; an operand may
	 * emit a constant.
	 */
	for (index = 0U; index < operands; index++) {
		operand_count[index] = drv_gpu_spirv_operand(parser,
							     word[5U + index],
							     operand[index]);
		if (operand_count[index] != components) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "extended instruction operand");
			return error;
		}
	}

	/*
	 * The integer functions' 16-bit operands made whole: sign
	 * extended for SAbs, SSign, SMin, SMax and SClamp, zero extended for
	 * UMin, UMax and UClamp; each operand of the result's width.
	 */
	width = 0U;
	if (integers != 0)
		width = drv_gpu_spirv_int_width(parser, word[1]);
	for (index = 0U; index < operands && width != 0U; index++) {
		/* Resolves the declared operand shape before comparing it. */
		source_shape =
		    drv_gpu_spirv_operand_int_width(parser, word[5U + index]);

		/* Requires the shape accepted by this lowering operation. */
		if (source_shape != width) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "extended instruction operand of another width");
			return error;
		}
	}

	/* Classifies unsigned minimum, maximum and clamp separately from signed functions. */
	is_signed = 0;
	if (function != GLSL_UMIN &&
	    function != GLSL_UMAX &&
	    function != GLSL_UCLAMP)
		is_signed = 1;
	for (index = 0U; index < operands * components && width == 16U; index++) {
		operand[index / components][index % components] =
		    drv_gpu_spirv_extend16(
			parser,
			operand[index / components][index % components],
			width,
			is_signed);
	}

	/*
	 * Declares the result; its scalars are named by the lowering of each
	 * component.
	 */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* Lowers each component on its own. */
	for (index = 0U; index < components; index++) {
		record->comp[index] =
		    drv_gpu_spirv_lower_extended_component(parser,
							   function,
							   operand,
							   index);
	}

	/* Succeeded: the function is lowered. */
	return 0;
}

/*
 * Lowers one component of a per-component GLSL.std.450 function and
 * returns the IR value of the result.
 *
 * Round and RoundEven both round a tie to the even integer (RNDE; Mesa
 * lowers Round to fround_even, which SPIR-V's choice of direction allows).
 * Pow is exp2(log2(x) * y) and FClamp is min(max(x, lo), hi), as Mesa
 * lowers them on Gen12 (nir lower_fpow, nir_fclamp); Exp and Log go through
 * exp2 and log2 with log2(e), Tan is sin / cos, Ceil is -floor(-x), FSign
 * keeps a zero or a NaN as it is (nir fsign), Step is x < edge ? 0 : 1 and
 * SmoothStep t * t * (3 - 2 t) with t = clamp((x - e0) / (e1 - e0), 0, 1)
 * (the GLSL specification).  FMix is x * (1 - a) + y * a, the definition of
 * the GLSL specification; Mesa's nir_lower_flrp may pick another
 * association.  The integer minimum, maximum, clamp and absolute value
 * compare and select, and SSign is 1, 0 or -1 by two comparisons.
 */
static uint32_t
drv_gpu_spirv_lower_extended_component(
	struct drv_gpu_spirv_parser *parser,
	uint32_t function,
	uint32_t operand[3][4],
	uint32_t component)
{
	uint32_t emitted_scalar;
	uint32_t x;
	uint32_t y;
	uint32_t a;
	uint32_t temporary;
	uint32_t other;
	uint32_t one;
	uint32_t zero;

	/* Names the component of each operand. */
	x = operand[0][component];
	y = operand[1][component];
	a = operand[2][component];

	/* Lowers by the function. */
	switch (function) {
	case GLSL_ROUND:
	case GLSL_ROUND_EVEN:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser,
					     DRV_GPU_IR_FROUND_EVEN,
					     x,
					     0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_TRUNC:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FTRUNC, x, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_FABS:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FABS, x, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_FLOOR:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FLOOR, x, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_FRACT:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FRACT, x, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_SIN:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_SIN, x, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_COS:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_COS, x, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_EXP2:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_EXP2, x, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_LOG2:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_LOG2, x, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_SQRT:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_SQRT, x, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_INVERSE_SQRT:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_RSQ, x, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_FMIN:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMIN, x, y);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_FMAX:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMAX, x, y);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_CEIL:
		/* -floor(-x). */
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FNEG, x, 0U);
		temporary = drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FLOOR,
						     temporary,
						     0U);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FNEG,
							  temporary,
							  0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_FSIGN:
		/*
		 * 1 above zero, -1 below it, x itself (a zero or a NaN)
		 * otherwise.
		 */
		zero = drv_gpu_spirv_shared_constant(parser,
						     &parser->zero_value,
						     DRV_GPU_IR_CONST,
						     FLOAT_ZERO_BITS);
		one = drv_gpu_spirv_shared_constant(parser,
						    &parser->one_value,
						    DRV_GPU_IR_CONST,
						    FLOAT_ONE_BITS);
		other =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FNEG, one, 0U);
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FLT, x, zero);
		temporary =
		    drv_gpu_spirv_select_value(parser, temporary, other, x);
		other =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FLT, zero, x);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_select_value(parser, other, one, temporary);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_RADIANS:
		/* x * pi / 180. */
		temporary =
		    drv_gpu_spirv_float_constant(parser, FLOAT_DEGREE_BITS);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FMUL,
							  x,
							  temporary);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_DEGREES:
		/* x * 180 / pi. */
		temporary =
		    drv_gpu_spirv_float_constant(parser, FLOAT_RADIAN_BITS);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FMUL,
							  x,
							  temporary);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_TAN:
		/* sin(x) / cos(x). */
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_COS, x, 0U);
		temporary = drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_RCP,
						     temporary,
						     0U);
		other = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_SIN, x, 0U);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FMUL,
							  other,
							  temporary);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_EXP:
		/* 2 ^ (x * log2(e)). */
		temporary =
		    drv_gpu_spirv_float_constant(parser, FLOAT_LOG2_E_BITS);
		temporary = drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FMUL,
						     x,
						     temporary);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_EXP2,
							  temporary,
							  0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_LOG:
		/* log2(x) * ln(2). */
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_LOG2, x, 0U);
		other = drv_gpu_spirv_float_constant(parser, FLOAT_LN_2_BITS);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FMUL,
							  temporary,
							  other);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_POW:
		/* 2 ^ (log2(x) * y). */
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_LOG2, x, 0U);
		temporary = drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FMUL,
						     temporary,
						     y);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_EXP2,
							  temporary,
							  0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_FCLAMP:
		/* The larger of x and lo, then the smaller of that and hi. */
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMAX, x, y);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FMIN,
							  temporary,
							  a);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_STEP:
		/*
		 * 0 where x (the second operand) is below the edge (the first),
		 * 1 elsewhere.
		 */
		zero = drv_gpu_spirv_shared_constant(parser,
						     &parser->zero_value,
						     DRV_GPU_IR_CONST,
						     FLOAT_ZERO_BITS);
		one = drv_gpu_spirv_shared_constant(parser,
						    &parser->one_value,
						    DRV_GPU_IR_CONST,
						    FLOAT_ONE_BITS);
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FLT, y, x);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_select_value(parser, temporary, zero, one);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_SMOOTH_STEP:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_smooth_step(parser, x, y, a);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_SABS:
		/* -x where x is negative. */
		zero = drv_gpu_spirv_integer_constant(parser, 0U);
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ILT, x, zero);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_absolute_integer(parser, x, temporary);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_SSIGN:
		/* -1 below zero, 1 above it, 0 at it. */
		zero = drv_gpu_spirv_integer_constant(parser, 0U);
		one = drv_gpu_spirv_integer_constant(parser, 1U);
		other = drv_gpu_spirv_integer_constant(parser, 0xFFFFFFFFU);
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ILT, x, zero);
		temporary =
		    drv_gpu_spirv_select_value(parser, temporary, other, zero);
		other =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ILT, zero, x);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_select_value(parser, other, one, temporary);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_SMIN:
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ILT, y, x);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_select_value(parser, temporary, y, x);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_UMIN:
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ULT, y, x);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_select_value(parser, temporary, y, x);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_SMAX:
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ILT, x, y);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_select_value(parser, temporary, y, x);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_UMAX:
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ULT, x, y);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_select_value(parser, temporary, y, x);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_SCLAMP:
		/* The larger of x and lo, then the smaller of that and hi. */
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ILT, x, y);
		temporary = drv_gpu_spirv_select_value(parser, temporary, y, x);
		other = drv_gpu_spirv_emit_value(parser,
						 DRV_GPU_IR_ILT,
						 a,
						 temporary);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_select_value(parser, other, a, temporary);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case GLSL_UCLAMP:
		/* The same with unsigned comparisons. */
		temporary =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ULT, x, y);
		temporary = drv_gpu_spirv_select_value(parser, temporary, y, x);
		other = drv_gpu_spirv_emit_value(parser,
						 DRV_GPU_IR_ULT,
						 a,
						 temporary);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_select_value(parser, other, a, temporary);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	default:
		break;
	}

	/* FMix: x * (1 - a) + y * a. */
	one = drv_gpu_spirv_shared_constant(parser,
					    &parser->one_value,
					    DRV_GPU_IR_CONST,
					    FLOAT_ONE_BITS);
	temporary = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FSUB, one, a);
	temporary =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMUL, x, temporary);
	other = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMUL, y, a);

	/* Succeeded: the sum of the two weighted operands. */
	emitted_scalar =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FADD, temporary, other);

	/*
	 * Preserves the scalar number while the caller handles a latched
	 * refusal.
	 */
	if (parser->error != 0)
		return emitted_scalar;

	/* Succeeded: reports the generated scalar number. */
	return emitted_scalar;
}

/*
 * Returns one component of smoothstep(e0, e1, x): t * t * (3 - 2 t), t =
 * clamp((x - e0) / (e1 - e0), 0, 1).
 */
static uint32_t
drv_gpu_spirv_smooth_step(
	struct drv_gpu_spirv_parser *parser,
	uint32_t edge0,
	uint32_t edge1,
	uint32_t x)
{
	uint32_t emitted_scalar;
	uint32_t zero;
	uint32_t one;
	uint32_t two;
	uint32_t three;
	uint32_t span;
	uint32_t t;
	uint32_t term;

	/* The constants the polynomial needs. */
	zero = drv_gpu_spirv_shared_constant(parser,
					     &parser->zero_value,
					     DRV_GPU_IR_CONST,
					     FLOAT_ZERO_BITS);
	one = drv_gpu_spirv_shared_constant(parser,
					    &parser->one_value,
					    DRV_GPU_IR_CONST,
					    FLOAT_ONE_BITS);
	two = drv_gpu_spirv_float_constant(parser, FLOAT_TWO_BITS);
	three = drv_gpu_spirv_float_constant(parser, FLOAT_THREE_BITS);

	/* t: where x lies between the edges, clamped to [0, 1]. */
	span = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FSUB, edge1, edge0);
	span = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_RCP, span, 0U);
	t = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FSUB, x, edge0);
	t = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMUL, t, span);
	t = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMAX, t, zero);
	t = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMIN, t, one);

	/* t * t * (3 - 2 t). */
	term = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMUL, two, t);
	term = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FSUB, three, term);
	term = drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMUL, t, term);

	/* Succeeded: the smooth step. */
	emitted_scalar =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FMUL, t, term);

	/*
	 * Preserves the scalar number while the caller handles a latched
	 * refusal.
	 */
	if (parser->error != 0)
		return emitted_scalar;

	/* Succeeded: reports the generated scalar number. */
	return emitted_scalar;
}

/*
 * Lowers the GLSL.std.450 functions of a whole square matrix: Determinant
 * by cofactor expansion along the first row, MatrixInverse as the
 * adjugate (each element's cofactor, transposed) times the reciprocal of
 * the determinant -- the definitions Mesa lowers them by
 * (vtn_glsl450.c, build_mat_det() and matrix_inverse()), the products
 * perhaps associated otherwise.
 */
static int
drv_gpu_spirv_lower_matrix_function(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t matrix[MAX_COMPONENTS];
	uint32_t columns_left[4];
	uint32_t rows_left[4];
	uint32_t matrix_count;
	uint32_t columns;
	uint32_t rows;
	uint32_t components;
	uint32_t expected;
	uint32_t determinant;
	uint32_t reciprocal;
	uint32_t cofactor;
	uint32_t column;
	uint32_t row;
	uint32_t index;
	uint32_t kept;

	/* The instruction must carry the one matrix. */
	if (count != 6U)
		return EINVAL;

	/* The operand must be a square float matrix. */
	matrix_count = drv_gpu_spirv_operand_wide(parser, word[5], matrix);
	drv_gpu_spirv_operand_shape(parser, word[5], &columns, &rows);
	if (matrix_count == 0U ||
	    columns < 2U ||
	    columns != rows ||
	    matrix_count != columns * rows) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "matrix function of something that is not a square matrix");
		return error;
	}

	/*
	 * The determinant is one float; the inverse a matrix of the operand's
	 * shape.
	 */
	if (word[4] == GLSL_DETERMINANT) {
		components = drv_gpu_spirv_float_components(parser, word[1]);
		expected = 1U;
	} else {
		components = drv_gpu_spirv_matrix_components(parser, word[1]);
		expected = matrix_count;
	}

	/* A result of another shape is refused. */
	if (components != expected) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "matrix function whose result is "
					     "not of the operand's shape");
		return error;
	}

	/* The whole matrix's determinant. */
	for (index = 0U; index < columns; index++) {
		columns_left[index] = index;
		rows_left[index] = index;
	}

	/* The whole matrix's determinant. */
	determinant = drv_gpu_spirv_minor_determinant(parser,
						      matrix,
						      rows,
						      columns_left,
						      rows_left,
						      columns);

	/* Declares the result; its scalars are named below. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* A determinant is the one value. */
	if (word[4] == GLSL_DETERMINANT) {
		record->comp[0] = determinant;
		return 0;
	}

	/*
	 * Element (row r, column c) of the inverse is the cofactor of the
	 * operand's element (row c, column r) over the determinant: the
	 * determinant of the operand without row c and column r, negated when
	 * r + c is odd.
	 */
	reciprocal =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_RCP, determinant, 0U);
	for (column = 0U; column < columns; column++) {
		for (row = 0U; row < rows; row++) {
			/* The operand's columns but r and rows but c. */
			kept = 0U;
			for (index = 0U; index < columns; index++) {
				if (index == row)
					continue;
				columns_left[kept] = index;
				kept++;
			}

			/* The operand's rows but c. */
			kept = 0U;
			for (index = 0U; index < rows; index++) {
				if (index == column)
					continue;
				rows_left[kept] = index;
				kept++;
			}

			/* The cofactor, with its sign, over the determinant. */
			cofactor =
			    drv_gpu_spirv_minor_determinant(parser,
							    matrix,
							    rows,
							    columns_left,
							    rows_left,
							    columns - 1U);
			if (((row + column) & 1U) != 0U) {
				cofactor =
				    drv_gpu_spirv_emit_value(parser,
							     DRV_GPU_IR_FNEG,
							     cofactor,
							     0U);
			}

			/* Publishes the scaled matrix cofactor in its result row and column. */
			record->comp[column * rows + row] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FMUL,
						     cofactor,
						     reciprocal);
		}
	}

	/* Succeeded: the inverse is lowered. */
	return 0;
}

/*
 * Emits the determinant of the square part of a matrix (its scalars column
 * after column, `rows` to a column) that the listed columns and rows keep,
 * `size` of each: an element for one, ad - bc for two, and the expansion
 * along the first kept row for more.  Returns its value.
 */
static uint32_t
drv_gpu_spirv_minor_determinant(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *matrix,
	uint32_t rows,
	const uint32_t *columns_kept,
	const uint32_t *rows_kept,
	uint32_t size)
{
	uint32_t sub_columns[4];
	uint32_t term;
	uint32_t other;
	uint32_t sum;
	uint32_t index;
	uint32_t kept;
	uint32_t column;

	/* One element is its own determinant. */
	if (size == 1U)
		return matrix[columns_kept[0] * rows + rows_kept[0]];

	/* Two by two: a d - b c. */
	if (size == 2U) {
		term = drv_gpu_spirv_emit_value(
		    parser,
		    DRV_GPU_IR_FMUL,
		    matrix[columns_kept[0] * rows + rows_kept[0]],
		    matrix[columns_kept[1] * rows + rows_kept[1]]);
		other = drv_gpu_spirv_emit_value(
		    parser,
		    DRV_GPU_IR_FMUL,
		    matrix[columns_kept[1] * rows + rows_kept[0]],
		    matrix[columns_kept[0] * rows + rows_kept[1]]);
		sum = drv_gpu_spirv_emit_value(parser,
					       DRV_GPU_IR_FSUB,
					       term,
					       other);
		return sum;
	}

	/*
	 * Larger: each element of the first row times its minor, the signs
	 * alternating.
	 */
	sum = NO_VALUE;
	for (column = 0U; column < size; column++) {
		/*
		 * The kept columns but this one, and every kept row but the
		 * first.
		 */
		kept = 0U;
		for (index = 0U; index < size; index++) {
			if (index == column)
				continue;
			sub_columns[kept] = columns_kept[index];
			kept++;
		}

		/* The element's minor. */
		other = drv_gpu_spirv_minor_determinant(parser,
							matrix,
							rows,
							sub_columns,
							rows_kept + 1,
							size - 1U);
		term = drv_gpu_spirv_emit_value(
		    parser,
		    DRV_GPU_IR_FMUL,
		    matrix[columns_kept[column] * rows + rows_kept[0]],
		    other);

		/* Adds the even terms and subtracts the odd ones. */
		if (sum == NO_VALUE) {
			sum = term;
		} else if ((column & 1U) != 0U) {
			sum = drv_gpu_spirv_emit_value(parser,
						       DRV_GPU_IR_FSUB,
						       sum,
						       term);
		} else {
			sum = drv_gpu_spirv_emit_value(parser,
						       DRV_GPU_IR_FADD,
						       sum,
						       term);
		}
	}

	/* Succeeded: the expansion. */
	return sum;
}

/*
 * Lowers PackHalf2x16 and UnpackHalf2x16: the two floats of a vec2 as the
 * low and the high 16-bit halves of an unsigned integer, and back, which
 * the EU converts (Mesa: pack_half_2x16_split and unpack_half_2x16_split,
 * brw_lower_pack.cpp and brw_fs_nir.cpp).
 */
static int
drv_gpu_spirv_lower_half(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t declared_width;
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t operand[4];
	uint32_t operand_count;
	uint32_t components;
	uint32_t half;

	/* The instruction must carry the one operand. */
	if (count != 6U)
		return EINVAL;
	operand_count = drv_gpu_spirv_operand(parser, word[5], operand);

	/* Packing: a vec2 into one unsigned integer. */
	if (word[4] == GLSL_PACK_HALF_2X16) {
		/*
		 * Reads the width before selecting the matching scalar
		 * representation.
		 */
		declared_width = drv_gpu_spirv_int_width(parser, word[1]);
		if (declared_width == 32U) {
			components =
			    drv_gpu_spirv_int_components(parser, word[1]);
		} else {
			components = 0U;
		}

		/* Requires two half components when packing them into one scalar. */
		if (operand_count != 2U || components != 1U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "PackHalf2x16 that is not of a vec2 into a uint");
			return error;
		}

		/* Creates the scalar result that owns the packed pair of half components. */
		record = drv_gpu_spirv_result(parser, word[2], word[1], 1U, 0);
		if (record == NULL)
			return EINVAL;
		record->comp[0] = drv_gpu_spirv_emit_value(parser,
							   DRV_GPU_IR_PACK_HALF,
							   operand[0],
							   operand[1]);
		return 0;
	}

	/* Unpacking: one unsigned integer into a vec2. */
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (operand_count != 1U || components != 2U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "UnpackHalf2x16 that is not of a uint into a vec2");
		return error;
	}

	/* Creates the two result scalars that receive the unpacked half components. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], 2U, 1);
	if (record == NULL)
		return EINVAL;

	/* Converts the low half, then the high one. */
	for (half = 0U; half < 2U; half++) {
		inst = drv_gpu_spirv_emit(parser,
					  DRV_GPU_IR_UNPACK_HALF,
					  record->comp[half],
					  operand[0],
					  0U);
		if (inst != NULL)
			inst->component = half;
	}

	/* Succeeded: the halves are lowered. */
	return 0;
}

/*
 * Lowers the GLSL.std.450 functions of whole vectors: Length is
 * sqrt(dot(v, v)), Distance the length of p0 - p1, Cross the three
 * differences of products, Normalize v * inversesqrt(dot(v, v)) (Mesa
 * lowers normalize to v / length(v), nir_fast_normalize, and folds the
 * reciprocal of the square root into frsq, which is this sequence) and
 * Reflect I - 2 dot(N, I) N (the GLSL specification).
 */
static int
drv_gpu_spirv_lower_geometric(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t source_shape;
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t first[4];
	uint32_t second[4];
	uint32_t difference[4];
	uint32_t first_count;
	uint32_t second_count;
	uint32_t components;
	uint32_t function;
	uint32_t square;
	uint32_t scale;
	uint32_t two;
	uint32_t index;

	/*
	 * Resolves the first operand, the vector every one of these functions
	 * takes.
	 */
	function = word[4];
	first_count = drv_gpu_spirv_operand(parser, word[5], first);
	if (first_count == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "extended instruction operand");
		return error;
	}

	/* Refuses the next incompatible part of this instruction. */
	/* Resolves the declared operand shape before comparing it. */
	source_shape = drv_gpu_spirv_operand_float_components(parser, word[5]);

	/* Requires the shape accepted by this lowering operation. */
	if (first_count != source_shape) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "extended instruction operand");
		return error;
	}

	/*
	 * Normalize and Length take one operand; Distance, Cross and Reflect a
	 * second of the first's size.
	 */
	second_count = 0U;
	if (function == GLSL_NORMALIZE || function == GLSL_LENGTH) {
		if (count != 6U)
			return EINVAL;
	} else {
		if (count != 7U)
			return EINVAL;
		second_count = drv_gpu_spirv_operand(parser, word[6], second);
		if (second_count != first_count) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "extended instruction operand");
			return error;
		}
	}

	/*
	 * A length or a distance is a float scalar; the others the operand's
	 * size.
	 */
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (function == GLSL_LENGTH || function == GLSL_DISTANCE) {
		if (components != 1U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "extended instruction operand");
			return error;
		}
	} else if (components != first_count) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "extended instruction operand");
		return error;
	}

	/* A cross product is of three-component vectors. */
	if (function == GLSL_CROSS && first_count != 3U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "cross product of vectors that do "
					     "not have three components");
		return error;
	}

	/* Declares the result; its scalars are named below. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* Lowers by the function. */
	switch (function) {
	case GLSL_LENGTH:
		/* sqrt(dot(v, v)). */
		square =
		    drv_gpu_spirv_dot_value(parser, first, first, first_count);
		record->comp[0] = drv_gpu_spirv_emit_value(parser,
							   DRV_GPU_IR_SQRT,
							   square,
							   0U);
		break;

	case GLSL_DISTANCE:
		/* The length of p0 - p1. */
		for (index = 0U; index < first_count; index++) {
			difference[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FSUB,
						     first[index],
						     second[index]);
		}

		/* Builds the squared vector length used by normalization. */
		square = drv_gpu_spirv_dot_value(parser,
						 difference,
						 difference,
						 first_count);
		record->comp[0] = drv_gpu_spirv_emit_value(parser,
							   DRV_GPU_IR_SQRT,
							   square,
							   0U);
		break;

	case GLSL_CROSS:
		/* (a.y b.z - a.z b.y, a.z b.x - a.x b.z, a.x b.y - a.y b.x). */
		for (index = 0U; index < 3U; index++) {
			square =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FMUL,
						     first[(index + 1U) % 3U],
						     second[(index + 2U) % 3U]);
			scale =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FMUL,
						     first[(index + 2U) % 3U],
						     second[(index + 1U) % 3U]);
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FSUB,
						     square,
						     scale);
		}

		break;

	case GLSL_NORMALIZE:
		/* v times the inverse of its length. */
		square =
		    drv_gpu_spirv_dot_value(parser, first, first, first_count);
		scale = drv_gpu_spirv_emit_value(parser,
						 DRV_GPU_IR_RSQ,
						 square,
						 0U);
		for (index = 0U; index < first_count; index++) {
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FMUL,
						     first[index],
						     scale);
		}

		break;

	default:
		/* Reflect: I - 2 dot(N, I) N. */
		two = drv_gpu_spirv_float_constant(parser, FLOAT_TWO_BITS);
		square =
		    drv_gpu_spirv_dot_value(parser, second, first, first_count);
		scale = drv_gpu_spirv_emit_value(parser,
						 DRV_GPU_IR_FMUL,
						 two,
						 square);
		for (index = 0U; index < first_count; index++) {
			square = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FMUL,
							  scale,
							  second[index]);
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FSUB,
						     first[index],
						     square);
		}

		break;
	}

	/* Succeeded: the function is lowered. */
	return 0;
}

/* Lowers OpFDiv per component as Mesa does (lower_fdiv): a * (1 / b). */
static int
drv_gpu_spirv_lower_divide(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t left[4];
	uint32_t right[4];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t components;
	uint32_t reciprocal;
	uint32_t index;

	/* The instruction must carry both operands. */
	if (count < 5U)
		return EINVAL;

	/* Resolves both operands; either may emit a constant. */
	left_count = drv_gpu_spirv_operand(parser, word[3], left);
	right_count = drv_gpu_spirv_operand(parser, word[4], right);

	/*
	 * Both operands and the result must be float scalars or vectors of one
	 * size.
	 */
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (components == 0U ||
	    left_count != components ||
	    right_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "division of operands that are not "
					 "float scalars / vectors of one size");
		return error;
	}

	/* Declares the result; its scalars are the products. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* The dividend times the reciprocal of the divisor, per component. */
	for (index = 0U; index < components; index++) {
		reciprocal = drv_gpu_spirv_emit_value(parser,
						      DRV_GPU_IR_RCP,
						      right[index],
						      0U);
		record->comp[index] = drv_gpu_spirv_emit_value(parser,
							       DRV_GPU_IR_FMUL,
							       left[index],
							       reciprocal);
	}

	/* Succeeded: the division is lowered. */
	return 0;
}

/* Lowers a float comparison per component to a Boolean. */
static int
drv_gpu_spirv_lower_compare(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t left[4];
	uint32_t right[4];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t components;
	uint32_t index;

	/* The instruction must carry both operands. */
	if (count != 5U)
		return EINVAL;

	/* Resolves both operands; either may emit a constant. */
	left_count = drv_gpu_spirv_operand(parser, word[3], left);
	right_count = drv_gpu_spirv_operand(parser, word[4], right);

	/* The operands must be float vectors of the Boolean result's size. */
	components = drv_gpu_spirv_bool_components(parser, word[1]);
	if (components == 0U ||
	    left_count != components ||
	    right_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "comparison of operands that are not float scalars / "
		    "vectors of the result's size");
		return error;
	}

	/* Declares the Boolean result. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* Compares each component pair. */
	for (index = 0U; index < components; index++) {
		record->comp[index] =
		    drv_gpu_spirv_lower_compare_component(parser,
							  opcode,
							  left[index],
							  right[index]);
	}

	/* Succeeded: the comparison is lowered. */
	return 0;
}

/*
 * Lowers one component of a float comparison, as Mesa's spirv_to_nir does
 * (vtn_alu.c): four tests (<, >=, ==, and the unordered !=), the operands
 * swapped for > and <=, the unordered <, >, <=, >= as the negation of the
 * opposite ordered test, FUnordEqual as == or either operand NaN, and
 * FOrdNotEqual as the unordered != with both operands numbers.
 */
static uint32_t
drv_gpu_spirv_lower_compare_component(
	struct drv_gpu_spirv_parser *parser,
	uint32_t opcode,
	uint32_t left,
	uint32_t right)
{
	uint32_t emitted_scalar;
	uint32_t test;
	uint32_t left_nan;
	uint32_t right_nan;
	uint32_t either_nan;
	uint32_t equal;
	uint32_t left_number;
	uint32_t right_number;
	uint32_t both_numbers;
	uint32_t different;

	/* Lowers by the comparison. */
	switch (opcode) {
	case OP_FORD_EQUAL:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FEQ,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_FUNORD_NOT_EQUAL:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FNEU,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_FORD_LESS_THAN:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FLT,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_FORD_GREATER_THAN:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FLT,
							  right,
							  left);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_FORD_LESS_THAN_EQUAL:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FGE,
							  right,
							  left);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_FORD_GREATER_THAN_EQUAL:
		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_FGE,
							  left,
							  right);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_FUNORD_LESS_THAN:
		/* Not left >= right. */
		test = drv_gpu_spirv_emit_value(parser,
						DRV_GPU_IR_FGE,
						left,
						right);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_NOT, test, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_FUNORD_GREATER_THAN:
		/* Not right >= left. */
		test = drv_gpu_spirv_emit_value(parser,
						DRV_GPU_IR_FGE,
						right,
						left);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_NOT, test, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_FUNORD_LESS_THAN_EQUAL:
		/* Not right < left. */
		test = drv_gpu_spirv_emit_value(parser,
						DRV_GPU_IR_FLT,
						right,
						left);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_NOT, test, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_FUNORD_GREATER_THAN_EQUAL:
		/* Not left < right. */
		test = drv_gpu_spirv_emit_value(parser,
						DRV_GPU_IR_FLT,
						left,
						right);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_NOT, test, 0U);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	case OP_FUNORD_EQUAL:
		/*
		 * left == right, or either is NaN (a NaN is not equal to
		 * itself).
		 */
		equal = drv_gpu_spirv_emit_value(parser,
						 DRV_GPU_IR_FEQ,
						 left,
						 right);
		left_nan = drv_gpu_spirv_emit_value(parser,
						    DRV_GPU_IR_FNEU,
						    left,
						    left);
		right_nan = drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FNEU,
						     right,
						     right);
		either_nan = drv_gpu_spirv_emit_value(parser,
						      DRV_GPU_IR_OR,
						      left_nan,
						      right_nan);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_OR,
							  equal,
							  either_nan);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;

	default:
		break;
	}

	/*
	 * FOrdNotEqual: left != right, and both are numbers (a number is equal
	 * to itself).
	 */
	different =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FNEU, left, right);
	left_number =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FEQ, left, left);
	right_number =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FEQ, right, right);
	both_numbers = drv_gpu_spirv_emit_value(parser,
						DRV_GPU_IR_AND,
						left_number,
						right_number);

	/* Succeeded: different and ordered. */
	emitted_scalar = drv_gpu_spirv_emit_value(parser,
						  DRV_GPU_IR_AND,
						  different,
						  both_numbers);

	/*
	 * Preserves the scalar number while the caller handles a latched
	 * refusal.
	 */
	if (parser->error != 0)
		return emitted_scalar;

	/* Succeeded: reports the generated scalar number. */
	return emitted_scalar;
}

/*
 * Lowers an integer comparison per component to a Boolean: equality, and
 * the signed or unsigned orderings, > and <= with the operands swapped
 * (Mesa's spirv_to_nir, vtn_alu.c).
 */
static int
drv_gpu_spirv_lower_integer_compare(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t source_shape;
	int error;
	struct drv_gpu_spirv_id *record;
	enum drv_gpu_shader_ir_op op;
	uint32_t left[4];
	uint32_t right[4];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t components;
	uint32_t index;
	uint32_t width;
	int is_signed;
	int swapped;

	/* The instruction must carry both operands. */
	if (count != 5U)
		return EINVAL;

	/* Resolves both operands; either may emit a constant. */
	left_count = drv_gpu_spirv_operand(parser, word[3], left);
	right_count = drv_gpu_spirv_operand(parser, word[4], right);

	/* The operands must be integer vectors of the Boolean result's size. */
	components = drv_gpu_spirv_bool_components(parser, word[1]);
	if (components == 0U ||
	    left_count != components ||
	    right_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "comparison of operands that are not integer scalars / "
		    "vectors of the result's size");
		return error;
	}

	/* Resolves the declared operand shape before comparing it. */
	source_shape = drv_gpu_spirv_operand_int_components(parser, word[3]);

	/* Requires the shape accepted by this lowering operation. */
	if (source_shape != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "comparison of operands that are not integer scalars / "
		    "vectors of the result's size");
		return error;
	}

	/* Refuses the next incompatible part of this instruction. */
	/* Resolves the declared operand shape before comparing it. */
	source_shape = drv_gpu_spirv_operand_int_components(parser, word[4]);

	/* Requires the shape accepted by this lowering operation. */
	if (source_shape != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "comparison of operands that are not integer scalars / "
		    "vectors of the result's size");
		return error;
	}

	/* Resolves the common integer width before comparing the two operands. */
	width = drv_gpu_spirv_operand_int_width(parser, word[3]);
	/* Resolves the declared operand shape before comparing it. */
	source_shape = drv_gpu_spirv_operand_int_width(parser, word[4]);

	/* Requires the shape accepted by this lowering operation. */
	if (source_shape != width) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "comparison of operands of different widths");
		return error;
	}

	/* Picks the test and whether the operands are swapped. */
	swapped = 0;
	switch (opcode) {
	case OP_IEQUAL:
		op = DRV_GPU_IR_IEQ;
		break;

	case OP_INOT_EQUAL:
		op = DRV_GPU_IR_INE;
		break;

	case OP_ULESS_THAN:
		op = DRV_GPU_IR_ULT;
		break;

	case OP_SLESS_THAN:
		op = DRV_GPU_IR_ILT;
		break;

	case OP_UGREATER_THAN:
		op = DRV_GPU_IR_ULT;
		swapped = 1;
		break;

	case OP_SGREATER_THAN:
		op = DRV_GPU_IR_ILT;
		swapped = 1;
		break;

	case OP_UGREATER_THAN_EQUAL:
		op = DRV_GPU_IR_UGE;
		break;

	case OP_SGREATER_THAN_EQUAL:
		op = DRV_GPU_IR_IGE;
		break;

	case OP_ULESS_THAN_EQUAL:
		op = DRV_GPU_IR_UGE;
		swapped = 1;
		break;

	default:
		/* OpSLessThanEqual. */
		op = DRV_GPU_IR_IGE;
		swapped = 1;
		break;
	}

	/*
	 * 16-bit operands made whole: signed for the signed orderings, unsigned
	 * for the others and equality.
	 */
	is_signed = 0;
	if (op == DRV_GPU_IR_ILT || op == DRV_GPU_IR_IGE)
		is_signed = 1;
	for (index = 0U; index < components && width == 16U; index++) {
		left[index] = drv_gpu_spirv_extend16(parser,
						     left[index],
						     width,
						     is_signed);
		right[index] = drv_gpu_spirv_extend16(parser,
						      right[index],
						      width,
						      is_signed);
	}

	/* Declares the Boolean result. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* Compares each component pair. */
	for (index = 0U; index < components; index++) {
		if (swapped != 0) {
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     op,
						     right[index],
						     left[index]);
		} else {
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     op,
						     left[index],
						     right[index]);
		}
	}

	/* Succeeded: the comparison is lowered. */
	return 0;
}

/*
 * Lowers OpLogicalAnd, OpLogicalOr, OpLogicalNot, OpLogicalEqual and
 * OpLogicalNotEqual per component; the last two compare the all-ones /
 * zero words as integers.
 */
static int
drv_gpu_spirv_lower_logical(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	enum drv_gpu_shader_ir_op op;
	uint32_t left[4];
	uint32_t right[4];
	uint32_t left_count;
	uint32_t right_count;
	uint32_t components;
	uint32_t index;

	/* A not carries one operand, the others two. */
	if (opcode == OP_LOGICAL_NOT && count != 4U)
		return EINVAL;
	if (opcode != OP_LOGICAL_NOT && count != 5U)
		return EINVAL;

	/* Resolves the operands; the second of a not is the first again. */
	left_count = drv_gpu_spirv_operand(parser, word[3], left);
	right_count = left_count;
	kern_memcpy(right, left, sizeof(right));
	if (opcode != OP_LOGICAL_NOT)
		right_count = drv_gpu_spirv_operand(parser, word[4], right);

	/* The operands and the result must be Booleans of one size. */
	components = drv_gpu_spirv_bool_components(parser, word[1]);
	if (components == 0U ||
	    left_count != components ||
	    right_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "logical operation on operands that are not Booleans of "
		    "the result's size");
		return error;
	}

	/* Chooses the IR operation of the SPIR-V one. */
	if (opcode == OP_LOGICAL_AND) {
		op = DRV_GPU_IR_AND;
	} else if (opcode == OP_LOGICAL_OR) {
		op = DRV_GPU_IR_OR;
	} else if (opcode == OP_LOGICAL_EQUAL) {
		op = DRV_GPU_IR_IEQ;
	} else if (opcode == OP_LOGICAL_NOT_EQUAL) {
		op = DRV_GPU_IR_INE;
	} else {
		op = DRV_GPU_IR_NOT;
	}

	/* Declares the result; its scalars are named by the operations. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* Emits one operation per component. */
	for (index = 0U; index < components; index++) {
		record->comp[index] = drv_gpu_spirv_emit_value(parser,
							       op,
							       left[index],
							       right[index]);
	}

	/* Succeeded: the logical operation is lowered. */
	return 0;
}

/*
 * Lowers OpAny and OpAll: the components of a Boolean vector folded into
 * one Boolean, by an or for OpAny and an and for OpAll.  The Booleans are
 * all-ones or zero words, so the bitwise fold is the logical one.
 */
static int
drv_gpu_spirv_lower_any_all(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	enum drv_gpu_shader_ir_op op;
	uint32_t vector[4];
	uint32_t vector_count;
	uint32_t vector_type;
	uint32_t vector_bools;
	uint32_t result_bools;
	uint32_t folded;
	uint32_t index;

	/* The instruction carries the result type, the result and the vector. */
	if (count != 4U)
		return EINVAL;

	/* Resolves the vector and counts the Booleans of both types. */
	vector_count = drv_gpu_spirv_operand(parser, word[3], vector);
	vector_type = drv_gpu_spirv_operand_type(parser, word[3]);
	vector_bools = drv_gpu_spirv_bool_components(parser, vector_type);
	result_bools = drv_gpu_spirv_bool_components(parser, word[1]);

	/* The result must be one Boolean, the operand Booleans. */
	if (result_bools != 1U ||
	    vector_count == 0U ||
	    vector_bools != vector_count) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "any or all of something that is not a Boolean vector, or "
		    "into something that is not a Boolean");
		return error;
	}

	/* Chooses the fold of the SPIR-V operation. */
	if (opcode == OP_ANY) {
		op = DRV_GPU_IR_OR;
	} else {
		op = DRV_GPU_IR_AND;
	}

	/* Declares the result; its scalar is named by the fold. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], 1U, 0);
	if (record == NULL)
		return EINVAL;

	/* Folds the components, the first as it is. */
	folded = vector[0];
	for (index = 1U; index < vector_count; index++)
		folded = drv_gpu_spirv_emit_value(parser,
						  op,
						  folded,
						  vector[index]);
	record->comp[0] = folded;

	/* Succeeded: the fold is lowered. */
	return 0;
}

/*
 * Lowers OpSelect per component: a scalar condition applies to every
 * component, a vector one component by component.
 */
static int
drv_gpu_spirv_lower_select(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t condition[4];
	uint32_t taken[4];
	uint32_t other[4];
	uint32_t condition_count;
	uint32_t taken_count;
	uint32_t other_count;
	uint32_t components;
	uint32_t chosen;
	uint32_t index;

	/* The instruction must carry the condition and both values. */
	if (count != 6U)
		return EINVAL;

	/* Resolves the condition and the values; any may emit a constant. */
	condition_count = drv_gpu_spirv_operand(parser, word[3], condition);
	taken_count = drv_gpu_spirv_operand(parser, word[4], taken);
	other_count = drv_gpu_spirv_operand(parser, word[5], other);

	/*
	 * The values have the result's size; the condition is one Boolean or
	 * one to a component.
	 */
	components = drv_gpu_spirv_value_components(parser, word[1]);
	if (components == 0U ||
	    taken_count != components ||
	    other_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpSelect of values that are not scalars / vectors of the "
		    "result's size");
		return error;
	}

	/* Requires a scalar condition or one condition component per selected value. */
	if (condition_count != 1U && condition_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "OpSelect condition of another size");
		return error;
	}

	/* Declares the result as fresh scalars. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 1);
	if (record == NULL)
		return EINVAL;

	/* Emits one selection per component. */
	for (index = 0U; index < components; index++) {
		/* A scalar condition chooses for every component. */
		chosen = condition[0];
		if (condition_count != 1U)
			chosen = condition[index];

		/*
		 * The selection reads three sources; the third is set after the
		 * emit.
		 */
		inst = drv_gpu_spirv_emit(parser,
					  DRV_GPU_IR_SELECT,
					  record->comp[index],
					  chosen,
					  taken[index]);
		if (inst != NULL)
			inst->src[2] = other[index];
	}

	/* Succeeded: the selection is lowered. */
	return 0;
}

/*
 * Lowers a sample of a 2D combined image sampler of floats at a two-float
 * coordinate, four float results dst .. dst + 3 (any other sample is
 * drv_gpu_spirv_lower_texture()'s): OpImageSampleImplicitLod (texture(),
 * with a Bias or not) and OpImageSampleExplicitLod with a Lod
 * (textureLod()), either with a ConstOffset (textureOffset()) of -8 .. 7
 * texels.  Any other image operand is refused.  An implicit level outside a
 * fragment shader is level 0.
 */
static int
drv_gpu_spirv_lower_sample(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *sampler;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_shader_ir_inst *inst;
	enum drv_gpu_shader_ir_op op;
	uint32_t coordinate[4];
	uint32_t scalars[4];
	uint32_t coordinate_count;
	uint32_t scalar_count;
	uint32_t components;
	uint32_t operands;
	uint32_t next;
	uint32_t level;
	uint32_t texel_offset;

	/* The instruction must carry the sampler and the coordinate. */
	if (count < 5U)
		return EINVAL;

	/*
	 * Any image but a 2D one of floats, and gradients, take the general
	 * message.
	 */
	sampler = drv_gpu_spirv_id(parser, word[3]);
	type = drv_gpu_spirv_image_type(parser, sampler);
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (type == NULL ||
	    type->image_dim != DIM_2D ||
	    type->image_arrayed != 0U ||
	    components != 4U ||
	    (count > 5U &&
	    (word[5] & IMAGE_OPERAND_GRAD) != 0U)) {
		error = drv_gpu_spirv_lower_texture(parser,
						    word,
						    count,
						    opcode,
						    offset);
		return error;
	}

	/* Resolves the coordinate; it may emit a constant. */
	coordinate_count = drv_gpu_spirv_operand(parser, word[4], coordinate);

	/*
	 * Only a loaded combined sampler at a two-float coordinate, giving a
	 * four-float result, is lowered.
	 */
	if (sampler == NULL ||
	    sampler->kind != ID_SAMPLED_IMAGE ||
	    coordinate_count != 2U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "sample that is not of a sampler2D at a vec2");
		return error;
	}

	/* Resolves the floating result shape before building the sampler message. */
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (components != 4U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "sample that is not of a sampler2D at a vec2");
		return error;
	}

	/* The image operands, and their values in the order of their bits. */
	operands = 0U;
	if (count > 5U)
		operands = word[5];
	if ((operands & ~(IMAGE_OPERAND_BIAS | IMAGE_OPERAND_LOD |
			  IMAGE_OPERAND_CONST_OFFSET)) != 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "sample with image operands other "
					     "than Bias, Lod and ConstOffset");
		return error;
	}

	/* Starts the optional image operands after the depth-reference scalar. */
	next = 6U;

	/* A bias moves the level of detail texture() chooses. */
	op = DRV_GPU_IR_SAMPLE;
	level = 0U;
	if ((operands & IMAGE_OPERAND_BIAS) != 0U) {
		if (opcode != OP_IMAGE_SAMPLE_IMPLICIT_LOD || next >= count)
			return EINVAL;
		scalar_count =
		    drv_gpu_spirv_operand(parser, word[next], scalars);
		if (scalar_count != 1U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "sample with a bias that is not a float");
			return error;
		}

		/* Selects a biased sample message after resolving its bias operand. */
		op = DRV_GPU_IR_SAMPLE_BIAS;
		level = scalars[0];
		next++;
	}

	/* A level of detail replaces the one the derivatives would choose. */
	if ((operands & IMAGE_OPERAND_LOD) != 0U) {
		if (opcode != OP_IMAGE_SAMPLE_EXPLICIT_LOD || next >= count)
			return EINVAL;
		scalar_count =
		    drv_gpu_spirv_operand(parser, word[next], scalars);
		if (scalar_count != 1U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error =
			    drv_gpu_spirv_refuse(parser,
						 opcode,
						 offset,
						 "sample with a level of "
						 "detail that is not a float");
			return error;
		}

		/* Selects an explicit-level sample message after resolving its level operand. */
		op = DRV_GPU_IR_SAMPLE_LOD;
		level = scalars[0];
		next++;
	}

	/*
	 * An explicit sample without a level of detail takes gradients, which
	 * are not lowered.
	 */
	if (opcode == OP_IMAGE_SAMPLE_EXPLICIT_LOD &&
	    op != DRV_GPU_IR_SAMPLE_LOD) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "sample with gradients");
		return error;
	}

	/*
	 * An implicit level outside a fragment shader is level 0, as on the
	 * general path; a bias has no level to move there.
	 */
	if (opcode == OP_IMAGE_SAMPLE_IMPLICIT_LOD &&
	    parser->ir->stage != DRV_GPU_STAGE_FRAGMENT) {
		op = DRV_GPU_IR_SAMPLE_LOD;
		level = drv_gpu_spirv_float_constant(parser, FLOAT_ZERO_BITS);
	}

	/* A constant offset moves the texel grid. */
	texel_offset = 0U;
	if ((operands & IMAGE_OPERAND_CONST_OFFSET) != 0U) {
		if (next >= count)
			return EINVAL;
		error = drv_gpu_spirv_texel_offset(parser,
						   word[next],
						   &texel_offset,
						   opcode,
						   offset);
		if (error != 0)
			return error;
		next++;
	}

	/* Every operand must have been read. */
	if (count > 5U && next != count)
		return EINVAL;

	/* Declares the result as four fresh scalars. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], 4U, 1);
	if (record == NULL)
		return EINVAL;

	/*
	 * The reply is four consecutive values, so the scalars must be
	 * consecutive.
	 */
	if (record->comp[1] != record->comp[0] + 1U ||
	    record->comp[3] != record->comp[0] + 3U)
		return EINVAL;

	/*
	 * Emits the sample: set in `location`, binding in `immediate`, the
	 * offset in `component`, a level in src[2].
	 */
	inst = drv_gpu_spirv_emit(parser,
				  op,
				  record->comp[0],
				  coordinate[0],
				  coordinate[1]);
	if (inst != NULL) {
		inst->immediate = sampler->binding;
		inst->location = sampler->set;
		inst->element = sampler->descriptor_element;
		inst->component = texel_offset;
		if (op != DRV_GPU_IR_SAMPLE)
			inst->src[2] = level;
		drv_gpu_spirv_guard(parser, inst);
	}

	/* Succeeded: the sample is lowered. */
	return 0;
}

/*
 * Packs a constant texel offset (an integer scalar or a vector of two or
 * three components, each -8 .. 7) the way the sampler message header takes
 * it (Mesa's brw_texture_offset(), brw_fs_nir.cpp): u in bits 11:8, v in
 * bits 7:4, r in bits 3:0.
 */
static int
drv_gpu_spirv_texel_offset(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t *bits,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *component;
	uint32_t members[3];
	uint32_t member_count;
	int32_t value;
	uint32_t index;

	/*
	 * The offset must be a constant integer scalar, or a vector of two or
	 * three.
	 */
	record = drv_gpu_spirv_id(parser, id);
	if (record == NULL) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "texel offset that is not a constant");
		return error;
	}

	/* Resolves the texel offset from a declared integer constant. */
	if (record->kind == ID_CONSTANT) {
		members[0] = id;
		member_count = 1U;
	} else if (record->kind == ID_CONSTANT_COMPOSITE &&
		   record->count >= 2U && record->count <= 3U) {
		member_count = record->count;
		for (index = 0U; index < member_count; index++)
			members[index] = record->members[index].type;
	} else {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "texel offset that is not a constant");
		return error;
	}

	/* Packs each component, u first. */
	*bits = 0U;
	for (index = 0U; index < member_count; index++) {
		component = drv_gpu_spirv_id(parser, members[index]);
		if (component == NULL || component->kind != ID_CONSTANT) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "texel offset that is not a constant");
			return error;
		}

		/* The hardware takes -8 .. 7. */
		value = (int32_t)component->constant;
		if (value < -8 || value > 7) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "texel offset outside -8 .. 7");
			return error;
		}

		/* Packs this signed texel offset into its message nibble. */
		*bits |= ((uint32_t)value & 0xFU) << (8U - 4U * index);
	}

	/* Succeeded: the offset bits. */
	return 0;
}

/*
 * Finds the image type of a loaded combined image sampler or of the image
 * OpImage takes from it; NULL for anything else.
 */
static struct drv_gpu_spirv_id *
drv_gpu_spirv_image_type(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *image)
{
	struct drv_gpu_spirv_id *type;

	/* Only a loaded sampler or its image has an image type. */
	if (image == NULL || image->kind != ID_SAMPLED_IMAGE)
		return NULL;

	/* A sampled image type names its image type. */
	type = drv_gpu_spirv_id(parser, image->type);
	if (type != NULL && type->kind == ID_TYPE_SAMPLED_IMAGE)
		type = drv_gpu_spirv_id(parser, type->type);

	/* Succeeded: the image type, or none. */
	if (type == NULL || type->kind != ID_TYPE_IMAGE)
		return NULL;
	return type;
}

/*
 * Appends one parameter to a sampler message's list; a list longer than a
 * message takes still counts, so the emit refuses it.
 */
static void
drv_gpu_spirv_texture_param(
	uint32_t *params,
	uint32_t *count,
	uint32_t value)
{
	/* Drops what would overflow; the count still grows. */
	if (*count < DRV_GPU_IR_TEXTURE_MAX_PARAMS)
		params[*count] = value;
	(*count)++;

	/* Succeeded: the next texture operand is part of the message. */
	return;
}

/*
 * Reports the shape an image type gives a TEXTURE instruction: its kind
 * (a 1D image is of the 2D kind) and whether it is an array or
 * multisampled.
 */
static uint32_t
drv_gpu_spirv_image_shape(
	const struct drv_gpu_spirv_id *type)
{
	uint32_t shape;

	/* The kind by the image's Dim; 1D and 2D share the 2D kind. */
	shape = DRV_GPU_IR_IMAGE_2D;
	if (type->image_dim == DIM_3D) {
		shape = DRV_GPU_IR_IMAGE_3D;
	} else if (type->image_dim == DIM_CUBE) {
		shape = DRV_GPU_IR_IMAGE_CUBE;
	} else if (type->image_dim == DIM_BUFFER) {
		shape = DRV_GPU_IR_IMAGE_BUFFER;
	}

	/* An array's layer follows the coordinate. */
	if (type->image_arrayed != 0U)
		shape |= DRV_GPU_IR_IMAGE_ARRAYED;

	/* A multisampled image is fetched with the sample as its layer. */
	if (type->image_ms != 0U)
		shape |= DRV_GPU_IR_IMAGE_MULTISAMPLED;

	/* Succeeded: the shape the instruction carries. */
	return shape;
}

/*
 * Emits a TEXTURE instruction: copies the parameters into a run of fresh
 * consecutive values and defines four fresh consecutive results, the
 * first returned in *first.
 */
static int
drv_gpu_spirv_emit_texture(
	struct drv_gpu_spirv_parser *parser,
	const struct drv_gpu_spirv_id *image,
	uint32_t image_shape,
	const uint32_t *params,
	uint32_t param_count,
	uint32_t message,
	uint32_t texel_offset,
	uint32_t *first)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t run;
	uint32_t value;
	uint32_t index;

	/* Refuses more parameters than a message takes. */
	if (param_count == 0U || param_count > DRV_GPU_IR_TEXTURE_MAX_PARAMS)
		return EINVAL;

	/* Copies the parameters into consecutive values. */
	run = parser->ir->value_count;
	for (index = 0U; index < param_count; index++) {
		value = drv_gpu_spirv_new_value(parser);
		(void)drv_gpu_spirv_emit(parser,
					 DRV_GPU_IR_MOVE,
					 value,
					 params[index],
					 0U);
	}

	/* Four consecutive results. */
	*first = parser->ir->value_count;
	for (index = 0U; index < 4U; index++)
		(void)drv_gpu_spirv_new_value(parser);

	/*
	 * Emits the message: set in `location`, binding in `immediate`, the
	 * type and the offset in `component`.
	 */
	inst = drv_gpu_spirv_emit(parser,
				  DRV_GPU_IR_TEXTURE,
				  *first,
				  run,
				  param_count);
	if (inst != NULL) {
		inst->immediate = image->binding;
		inst->location = image->set;
		inst->element = image->descriptor_element;
		inst->component = message | (texel_offset << 8);
		inst->image_shape = image_shape;
		drv_gpu_spirv_guard(parser, inst);
	}

	/* Succeeded unless the emit failed, which the parser latched. */
	return parser->error;
}

/*
 * Lowers OpImage: the image of a loaded combined image sampler names the same
 * binding.
 */
static int
drv_gpu_spirv_lower_image(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *sampled;
	struct drv_gpu_spirv_id *record;

	/* The instruction must carry the sampled image. */
	if (count != 4U)
		return EINVAL;

	/* Only the image of a loaded combined sampler is lowered. */
	sampled = drv_gpu_spirv_id(parser, word[3]);
	if (sampled == NULL || sampled->kind != ID_SAMPLED_IMAGE) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "image of something that is not a loaded sampler");
		return error;
	}

	/*
	 * The result names the same binding with the image's type; it emits
	 * nothing.
	 */
	record = drv_gpu_spirv_id(parser, word[2]);
	if (record == NULL || record->kind != ID_NONE)
		return EINVAL;
	record->kind = ID_SAMPLED_IMAGE;
	record->binding = sampled->binding;
	record->set = sampled->set;
	record->type = word[1];
	drv_gpu_spirv_descriptor_copy(record, sampled);

	/* Succeeded: the image is named. */
	return 0;
}

/*
 * Lowers the samples drv_gpu_spirv_lower_sample() does not: of a 1D, 3D or
 * cube image or an array (the coordinate's component after the image's
 * dimensions is the layer), with a depth reference (OpImageSampleDref*),
 * projective (OpImageSampleProj*: the coordinate and the reference divided
 * by the component after the image's dimensions), with gradients (Grad),
 * or of an integer image; as Mesa builds the message on Gen12.0
 * (lower_sampler_logical_send(), brw_lower_logical_sends.cpp): the
 * reference, then the bias or the level, then the coordinate, each
 * component followed by its two gradients for sample_d, the layer last.
 * A 1D image is a 2D surface one texel high to the executor, so its
 * coordinate gets v = 0 and its layer moves to r.  An implicit level
 * outside a fragment shader is level 0.
 */
static int
drv_gpu_spirv_lower_texture(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t declared_width;
	int error;
	struct drv_gpu_spirv_id *image;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_spirv_id *record;
	uint32_t coordinate[4];
	uint32_t position[4];
	uint32_t dx[4];
	uint32_t dy[4];
	uint32_t scalars[4];
	uint32_t params[DRV_GPU_IR_TEXTURE_MAX_PARAMS];
	uint32_t param_count;
	uint32_t coordinate_count;
	uint32_t scalar_count;
	uint32_t gradient_count;
	uint32_t dimensions;
	uint32_t position_count;
	uint32_t components;
	uint32_t operands;
	uint32_t next;
	uint32_t reference;
	uint32_t level;
	uint32_t divisor;
	uint32_t zero;
	uint32_t message;
	uint32_t texel_offset;
	uint32_t shape;
	uint32_t first;
	uint32_t index;
	int compare;
	int projective;
	int explicit_level;
	int has_bias;
	int has_level;
	int has_gradient;

	/* The instruction must carry the image and the coordinate. */
	if (count < 5U)
		return EINVAL;

	/*
	 * Resolves the image and its type; a 1D, 2D, 3D or cube image is
	 * lowered.
	 */
	image = drv_gpu_spirv_id(parser, word[3]);
	type = drv_gpu_spirv_image_type(parser, image);
	if (type == NULL) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "sample of something that is not a loaded sampler");
		return error;
	}

	/* Refuses image dimensions outside the frontend's supported sampler profile. */
	if (type->image_dim > DIM_CUBE) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "sample of an image that is not 1D, 2D, 3D or cube");
		return error;
	}

	/* Derives the coordinate dimensions from the declared image type. */
	dimensions = type->image_dim + 1U;
	if (type->image_dim == DIM_CUBE)
		dimensions = 3U;

	/*
	 * The kind of sample: a compare, a projective one, one at an explicit
	 * level.
	 */
	compare = 0;
	if (opcode == OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD ||
	    opcode == OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD ||
	    opcode == OP_IMAGE_SAMPLE_PROJ_DREF_IMPLICIT_LOD ||
	    opcode == OP_IMAGE_SAMPLE_PROJ_DREF_EXPLICIT_LOD)
		compare = 1;
	projective = 0;
	if (opcode >= OP_IMAGE_SAMPLE_PROJ_IMPLICIT_LOD &&
	    opcode <= OP_IMAGE_SAMPLE_PROJ_DREF_EXPLICIT_LOD)
		projective = 1;
	explicit_level = 0;
	if (opcode == OP_IMAGE_SAMPLE_EXPLICIT_LOD ||
	    opcode == OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD ||
	    opcode == OP_IMAGE_SAMPLE_PROJ_EXPLICIT_LOD ||
	    opcode == OP_IMAGE_SAMPLE_PROJ_DREF_EXPLICIT_LOD)
		explicit_level = 1;

	/*
	 * The coordinate: the image's dimensions, the layer of an array, the
	 * divisor of a projective sample.
	 */
	coordinate_count = drv_gpu_spirv_operand(parser, word[4], coordinate);
	position_count = dimensions + type->image_arrayed;
	if (projective != 0 && type->image_arrayed != 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "projective sample of an array");
		return error;
	}

	/* Requires every spatial and projective coordinate used by the sample. */
	if (coordinate_count < position_count + (uint32_t)projective) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "sample at a coordinate shorter than the image's");
		return error;
	}

	/* The depth reference of a compare. */
	next = 5U;
	reference = NO_VALUE;
	if (compare != 0) {
		scalar_count = 0U;
		if (next < count) {
			scalar_count =
			    drv_gpu_spirv_operand(parser, word[next], scalars);
		}

		/* Requires a scalar depth reference for a comparison sample. */
		if (scalar_count != 1U)
			return EINVAL;
		reference = scalars[0];
		next++;
	}

	/* The image operands. */
	operands = 0U;
	if (next < count) {
		operands = word[next];
		next++;
	}

	/* Refuses an operand that is not lowered. */
	if ((operands & ~(IMAGE_OPERAND_BIAS | IMAGE_OPERAND_LOD |
			  IMAGE_OPERAND_GRAD | IMAGE_OPERAND_CONST_OFFSET)) !=
	    0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "sample with image operands other than Bias, Lod, Grad and "
		    "ConstOffset");
		return error;
	}

	/*
	 * Their values in the order of their bits: a bias of an implicit level.
	 */
	has_bias = 0;
	has_level = 0;
	has_gradient = 0;
	level = NO_VALUE;
	if ((operands & IMAGE_OPERAND_BIAS) != 0U) {
		scalar_count = 0U;
		if (explicit_level == 0 && next < count) {
			scalar_count =
			    drv_gpu_spirv_operand(parser, word[next], scalars);
		}

		/* Requires a scalar bias operand for the selected sample operation. */
		if (scalar_count != 1U)
			return EINVAL;
		has_bias = 1;
		level = scalars[0];
		next++;
	}

	/* An explicit level. */
	if ((operands & IMAGE_OPERAND_LOD) != 0U) {
		scalar_count = 0U;
		if (explicit_level != 0 && next < count) {
			scalar_count =
			    drv_gpu_spirv_operand(parser, word[next], scalars);
		}

		/* Requires a scalar level operand for the selected sample operation. */
		if (scalar_count != 1U)
			return EINVAL;
		has_level = 1;
		level = scalars[0];
		next++;
	}

	/* Gradients, one per dimension of the image. */
	if ((operands & IMAGE_OPERAND_GRAD) != 0U) {
		if (explicit_level == 0 || next + 1U >= count)
			return EINVAL;
		scalar_count = drv_gpu_spirv_operand(parser, word[next], dx);
		gradient_count =
		    drv_gpu_spirv_operand(parser, word[next + 1U], dy);
		if (scalar_count != dimensions ||
		    gradient_count != dimensions) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "sample with gradients that are not the image's "
			    "dimensions");
			return error;
		}

		/* Records that the sample carries explicit coordinate derivatives. */
		has_gradient = 1;
		next += 2U;
	}

	/* A constant offset moves the texel grid. */
	texel_offset = 0U;
	if ((operands & IMAGE_OPERAND_CONST_OFFSET) != 0U) {
		if (next >= count)
			return EINVAL;
		error = drv_gpu_spirv_texel_offset(parser,
						   word[next],
						   &texel_offset,
						   opcode,
						   offset);
		if (error != 0)
			return error;
		next++;
	}

	/*
	 * Every operand must have been read, and an explicit sample has a level
	 * or gradients.
	 */
	if (next != count)
		return EINVAL;
	if (explicit_level != 0 &&
	    has_level == 0 &&
	    has_gradient == 0)
		return EINVAL;

	/* The result: four floats or integers, or one float for a compare. */
	/*
	 * Reads the width before selecting the matching scalar representation.
	 */
	declared_width = drv_gpu_spirv_int_width(parser, word[1]);
	if (declared_width == 16U) {
		components = 0U;
	} else {
		components = drv_gpu_spirv_value_components(parser, word[1]);
	}

	/* Requires the result shape associated with comparison or ordinary sampling. */
	if ((compare == 0 &&
	    components != 4U) ||
	    (compare != 0 &&
	    components != 1U)) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "sample whose result is not a "
					     "vec4 (or a float of a compare)");
		return error;
	}

	/*
	 * A projective sample divides the coordinate and the reference by the
	 * component after the image's.
	 */
	for (index = 0U; index < position_count; index++)
		position[index] = coordinate[index];
	if (projective != 0) {
		divisor = drv_gpu_spirv_emit_value(parser,
						   DRV_GPU_IR_RCP,
						   coordinate[dimensions],
						   0U);
		for (index = 0U; index < dimensions; index++) {
			position[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_FMUL,
						     coordinate[index],
						     divisor);
		}

		/* Prepends the comparison reference to the sampler operands. */
		if (reference != NO_VALUE) {
			reference = drv_gpu_spirv_emit_value(parser,
							     DRV_GPU_IR_FMUL,
							     reference,
							     divisor);
		}
	}

	/* An implicit level outside a fragment shader is level 0. */
	if (explicit_level == 0 &&
	    parser->ir->stage != DRV_GPU_STAGE_FRAGMENT) {
		has_bias = 0;
		has_level = 1;
		level = drv_gpu_spirv_float_constant(parser, FLOAT_ZERO_BITS);
	}

	/* The message the kind of sample takes. */
	if (has_gradient != 0) {
		message = DRV_GPU_IR_TEXTURE_SAMPLE_DERIVS;
		if (compare != 0)
			message = DRV_GPU_IR_TEXTURE_SAMPLE_DERIV_COMPARE;
	} else if (has_level != 0) {
		message = DRV_GPU_IR_TEXTURE_SAMPLE_LOD;
		if (compare != 0)
			message = DRV_GPU_IR_TEXTURE_SAMPLE_LOD_COMPARE;
	} else if (has_bias != 0) {
		message = DRV_GPU_IR_TEXTURE_SAMPLE_BIAS;
		if (compare != 0)
			message = DRV_GPU_IR_TEXTURE_SAMPLE_BIAS_COMPARE;
	} else {
		message = DRV_GPU_IR_TEXTURE_SAMPLE;
		if (compare != 0)
			message = DRV_GPU_IR_TEXTURE_SAMPLE_COMPARE;
	}

	/* The reference, then the bias or the level. */
	param_count = 0U;
	if (reference != NO_VALUE)
		drv_gpu_spirv_texture_param(params, &param_count, reference);
	if (has_bias != 0 || has_level != 0)
		drv_gpu_spirv_texture_param(params, &param_count, level);

	/*
	 * The coordinate, each component with its gradients; a 1D image's v is
	 * 0 (and so are its gradients).
	 */
	zero = NO_VALUE;
	if (type->image_dim == DIM_1D)
		zero = drv_gpu_spirv_float_constant(parser, FLOAT_ZERO_BITS);
	for (index = 0U; index < dimensions; index++) {
		drv_gpu_spirv_texture_param(params,
					    &param_count,
					    position[index]);
		if (has_gradient != 0) {
			drv_gpu_spirv_texture_param(params,
						    &param_count,
						    dx[index]);
			drv_gpu_spirv_texture_param(params,
						    &param_count,
						    dy[index]);
		}
	}

	/* A 1D image's v, and its gradients, after u. */
	if (type->image_dim == DIM_1D) {
		drv_gpu_spirv_texture_param(params, &param_count, zero);
		if (has_gradient != 0) {
			drv_gpu_spirv_texture_param(params, &param_count, zero);
			drv_gpu_spirv_texture_param(params, &param_count, zero);
		}
	}

	/*
	 * The layer of an array: r after a 1D or 2D coordinate, ai after a cube
	 * one.
	 */
	if (type->image_arrayed != 0U) {
		drv_gpu_spirv_texture_param(params,
					    &param_count,
					    position[dimensions]);
	}

	/* Emits the message. */
	shape = drv_gpu_spirv_image_shape(type);
	error = drv_gpu_spirv_emit_texture(parser,
					   image,
					   shape,
					   params,
					   param_count,
					   message,
					   texel_offset,
					   &first);
	if (error != 0)
		return error;

	/* The result names the reply's first components. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;
	for (index = 0U; index < components; index++)
		record->comp[index] = first + index;

	/* Succeeded: the sample is lowered. */
	return 0;
}

/*
 * Lowers OpImageGather (textureGather()) and OpImageDrefGather (a compare
 * gather) of a 2D or cube image or an array of them to the gather
 * messages: the reference of a compare, then the coordinate and the layer,
 * as a sample takes them; the channel a plain gather reads is a constant
 * 0 .. 3 carried in the instruction's `component`.  A ConstOffset moves the
 * texel grid; ConstOffsets, Offset and the other image operands are
 * refused.
 */
static int
drv_gpu_spirv_lower_gather(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *image;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *channel_record;
	uint32_t coordinate[4];
	uint32_t scalars[4];
	uint32_t params[DRV_GPU_IR_TEXTURE_MAX_PARAMS];
	uint32_t param_count;
	uint32_t coordinate_count;
	uint32_t scalar_count;
	uint32_t dimensions;
	uint32_t position_count;
	uint32_t components;
	uint32_t operands;
	uint32_t next;
	uint32_t message;
	uint32_t channel;
	uint32_t texel_offset;
	uint32_t shape;
	uint32_t first;
	uint32_t index;

	/* The instruction must carry the image, the coordinate and the channel or the reference. */
	if (count < 6U)
		return EINVAL;

	/* Resolves the image and its type; a 2D or cube image is gathered from. */
	image = drv_gpu_spirv_id(parser, word[3]);
	type = drv_gpu_spirv_image_type(parser, image);
	if (type == NULL) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "gather from something that is not a loaded sampler");
		return error;
	}

	/* Refuses an image a gather cannot read. */
	if (type->image_dim != DIM_2D &&
	    type->image_dim != DIM_CUBE) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "gather from an image that is not 2D or cube");
		return error;
	}

	/* The coordinate: the image's dimensions and the layer of an array. */
	dimensions = 2U;
	if (type->image_dim == DIM_CUBE)
		dimensions = 3U;
	position_count = dimensions + type->image_arrayed;
	coordinate_count = drv_gpu_spirv_operand(parser, word[4], coordinate);
	if (coordinate_count < position_count) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "gather at a coordinate shorter than the image's");
		return error;
	}

	/* A plain gather's channel is a constant from 0 to 3. */
	message = DRV_GPU_IR_TEXTURE_GATHER4;
	channel = 0U;
	scalars[0] = 0U;
	if (opcode == OP_IMAGE_GATHER) {
		channel_record = drv_gpu_spirv_id(parser, word[5]);
		if (channel_record == NULL ||
		    channel_record->kind != ID_CONSTANT ||
		    channel_record->constant > 3U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "gather of a channel that is not a constant 0 to 3");
			return error;
		}
		channel = channel_record->constant;
	}

	/* A compare gather's reference is one scalar. */
	if (opcode == OP_IMAGE_DREF_GATHER) {
		message = DRV_GPU_IR_TEXTURE_GATHER4_COMPARE;
		scalar_count = drv_gpu_spirv_operand(parser, word[5], scalars);
		if (scalar_count != 1U)
			return EINVAL;
	}

	/* The image operands. */
	next = 6U;
	operands = 0U;
	if (next < count) {
		operands = word[next];
		next++;
	}

	/* Refuses an operand that is not lowered. */
	if ((operands & ~IMAGE_OPERAND_CONST_OFFSET) != 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "gather with image operands other than ConstOffset");
		return error;
	}

	/* A constant offset moves the texel grid. */
	texel_offset = 0U;
	if ((operands & IMAGE_OPERAND_CONST_OFFSET) != 0U) {
		if (next >= count)
			return EINVAL;
		error = drv_gpu_spirv_texel_offset(parser,
						   word[next],
						   &texel_offset,
						   opcode,
						   offset);
		if (error != 0)
			return error;
		next++;
	}

	/* Every operand must have been read. */
	if (next != count)
		return EINVAL;

	/* The result is four floats or integers. */
	components = drv_gpu_spirv_value_components(parser, word[1]);
	if (components != 4U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "gather whose result is not a vec4");
		return error;
	}

	/* The reference of a compare, then the coordinate and the layer. */
	param_count = 0U;
	if (opcode == OP_IMAGE_DREF_GATHER)
		drv_gpu_spirv_texture_param(params, &param_count, scalars[0]);
	for (index = 0U; index < position_count; index++)
		drv_gpu_spirv_texture_param(params, &param_count, coordinate[index]);

	/* Emits the message with the channel in bits 7:5 of its type. */
	shape = drv_gpu_spirv_image_shape(type);
	error = drv_gpu_spirv_emit_texture(parser,
					   image,
					   shape,
					   params,
					   param_count,
					   message | (channel << DRV_GPU_IR_TEXTURE_CHANNEL_SHIFT),
					   texel_offset,
					   &first);
	if (error != 0)
		return error;

	/* The result names the reply. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], 4U, 0);
	if (record == NULL)
		return EINVAL;
	for (index = 0U; index < 4U; index++)
		record->comp[index] = first + index;

	/* Succeeded: the gather is lowered. */
	return 0;
}

/*
 * Lowers OpImageFetch (texelFetch()): the ld message at an integer
 * coordinate and level, u v lod r on Gen9+ (Mesa's
 * lower_sampler_logical_send()); a constant offset is added to the
 * coordinate, as Mesa lowers it for ld (nir_lower_tex's lower_txf_offset).
 * A 1D image gets v = 0, its layer r; a texel buffer (a buffer surface)
 * is read the same way at level 0, as Mesa's ld of a buffer is.  The
 * sample of a multisampled 2D image follows as the last parameter, where a
 * layer r would be: a backend whose executor describes the image as an
 * array of its samples (slices QPitch apart, MSFMT_MSS without a control
 * surface) reads it as that layer, and one whose image keeps its samples
 * within its tiles sends it as the sample of the multisample fetch
 * (ld2dms_w).
 */
static int
drv_gpu_spirv_lower_fetch(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t declared_width;
	uint32_t constant_scalar;
	int error;
	struct drv_gpu_spirv_id *image;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_spirv_id *record;
	uint32_t coordinate[4];
	uint32_t scalars[4];
	uint32_t params[DRV_GPU_IR_TEXTURE_MAX_PARAMS];
	uint32_t param_count;
	uint32_t coordinate_count;
	uint32_t position_count;
	uint32_t scalar_count;
	uint32_t operands;
	uint32_t next;
	uint32_t level;
	uint32_t texel_offset;
	uint32_t shift;
	uint32_t shape;
	uint32_t first;
	uint32_t index;
	uint32_t sample;
	int32_t moved;
	int buffer;

	/* The instruction must carry the image and the coordinate. */
	if (count < 5U)
		return EINVAL;

	/*
	 * Resolves the image; a 1D, 2D or 3D image, or a texel buffer, is
	 * fetched from.
	 */
	image = drv_gpu_spirv_id(parser, word[3]);
	type = drv_gpu_spirv_image_type(parser, image);
	if (type == NULL) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "fetch from something that is not an image");
		return error;
	}

	/*
	 * A texel buffer is fetched as a 1D image (its one coordinate, v = 0,
	 * level 0); it has no layers.
	 */
	buffer = 0;
	if (type->image_dim == DIM_BUFFER) {
		if (type->image_arrayed != 0U) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "fetch from an arrayed texel buffer");
			return error;
		}

		/* Selects the buffer-fetch interpretation of a texel-buffer image. */
		buffer = 1;
	} else if (type->image_dim > DIM_3D) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "fetch from something that is not a 1D, 2D or 3D image or "
		    "a texel buffer");
		return error;
	}

	/*
	 * A multisampled image is a 2D one, not an array (its samples are the
	 * executor's layers).
	 */
	if (type->image_ms != 0U &&
	    (type->image_dim != DIM_2D ||
	    (type->image_arrayed != 0U &&
	     (parser->features & DRV_GPU_SPIRV_FEATURE_QUERY_SAMPLES) == 0U))) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "fetch from a multisampled image "
					     "that is not 2D, or an array");
		return error;
	}

	/*
	 * The integer coordinate: the image's dimensions and the layer of an
	 * array (one for a texel buffer).
	 */
	coordinate_count = drv_gpu_spirv_operand(parser, word[4], coordinate);
	position_count = type->image_dim + 1U + type->image_arrayed;
	if (buffer != 0)
		position_count = 1U;
	if (coordinate_count != position_count) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "fetch at a coordinate that is not the image's");
		return error;
	}

	/* The image operands. */
	operands = 0U;
	next = 5U;
	if (next < count) {
		operands = word[next];
		next++;
	}

	/* Refuses an operand that is not lowered. */
	if ((operands & ~(IMAGE_OPERAND_LOD | IMAGE_OPERAND_CONST_OFFSET |
			  IMAGE_OPERAND_SAMPLE)) != 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "fetch with image operands other than "
					 "Lod, ConstOffset and Sample");
		return error;
	}

	/*
	 * A multisampled image is fetched from one sample, which only it has.
	 */
	if (type->image_ms != 0U && (operands & IMAGE_OPERAND_SAMPLE) == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "fetch from a multisampled image without a sample");
		return error;
	}

	/* Refuses a sample-number operand on a non-multisampled image. */
	if (type->image_ms == 0U && (operands & IMAGE_OPERAND_SAMPLE) != 0U)
		return EINVAL;

	/* The level. */
	level = NO_VALUE;
	if ((operands & IMAGE_OPERAND_LOD) != 0U) {
		scalar_count = 0U;
		if (next < count) {
			scalar_count =
			    drv_gpu_spirv_operand(parser, word[next], scalars);
		}

		/* Requires a scalar mip-level operand for the fetch message. */
		if (scalar_count != 1U)
			return EINVAL;
		level = scalars[0];
		next++;
	}

	/* The offset. */
	texel_offset = 0U;
	if ((operands & IMAGE_OPERAND_CONST_OFFSET) != 0U) {
		if (next >= count)
			return EINVAL;
		error = drv_gpu_spirv_texel_offset(parser,
						   word[next],
						   &texel_offset,
						   opcode,
						   offset);
		if (error != 0)
			return error;
		next++;
	}

	/*
	 * The sample (the operands come in bit order: Lod, ConstOffset, then
	 * Sample).
	 */
	sample = NO_VALUE;
	if ((operands & IMAGE_OPERAND_SAMPLE) != 0U) {
		scalar_count = 0U;
		if (next < count) {
			scalar_count =
			    drv_gpu_spirv_operand(parser, word[next], scalars);
		}

		/* Requires a scalar sample-number operand for the multisample fetch message. */
		if (scalar_count != 1U)
			return EINVAL;
		sample = scalars[0];
		next++;
	}

	/* Every operand must have been read. */
	if (next != count)
		return EINVAL;

	/* The result is four floats or integers. */
	/*
	 * Reads the width before selecting the matching scalar representation.
	 */
	declared_width = drv_gpu_spirv_int_width(parser, word[1]);
	if (declared_width == 16U) {
		scalar_count = 0U;
	} else {
		scalar_count = drv_gpu_spirv_value_components(parser, word[1]);
	}

	/* Requires the four-component result shape of this texel fetch. */
	if (scalar_count != 4U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "fetch whose result is not a vec4");
		return error;
	}

	/* A texel buffer has no level and no offset. */
	if (buffer != 0 &&
	    (level != NO_VALUE ||
	    texel_offset != 0U)) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "fetch from a texel buffer with a level or an offset");
		return error;
	}

	/* Adds the offset to each dimension of the coordinate. */
	for (index = 0U; index <= type->image_dim && texel_offset != 0U;
	     index++) {
		moved = (int32_t)(((texel_offset >> (8U - 4U * index)) & 0xFU)
				  << 28) >>
			28;
		if (moved == 0)
			continue;
		shift = drv_gpu_spirv_integer_constant(parser, (uint32_t)moved);
		coordinate[index] = drv_gpu_spirv_emit_value(parser,
							     DRV_GPU_IR_IADD,
							     coordinate[index],
							     shift);
	}

	/*
	 * u, then v (0 for a 1D image), the level (0 when absent) and r (a
	 * layer, or a 3D image's depth).
	 */
	if (level == NO_VALUE)
		level = drv_gpu_spirv_integer_constant(parser, 0U);
	param_count = 0U;
	drv_gpu_spirv_texture_param(params, &param_count, coordinate[0]);
	if (type->image_dim == DIM_1D || buffer != 0) {

		/*
		 * Resolves the scalar operand before constructing its enclosing
		 * operation.
		 */
		constant_scalar = drv_gpu_spirv_integer_constant(parser, 0U);
		drv_gpu_spirv_texture_param(params,
					    &param_count,
					    constant_scalar);
		drv_gpu_spirv_texture_param(params, &param_count, level);
		if (type->image_arrayed != 0U) {
			drv_gpu_spirv_texture_param(params,
						    &param_count,
						    coordinate[1]);
		}
	} else {
		drv_gpu_spirv_texture_param(params,
					    &param_count,
					    coordinate[1]);
		drv_gpu_spirv_texture_param(params, &param_count, level);
		if (position_count > 2U) {
			drv_gpu_spirv_texture_param(params,
						    &param_count,
						    coordinate[2]);
		}
	}

	/*
	 * The sample of a multisampled image, last, where its layer r would
	 * be (the image's shape tells the backend it is a sample).
	 */
	if (sample != NO_VALUE)
		drv_gpu_spirv_texture_param(params, &param_count, sample);

	/* Emits the message. */
	shape = drv_gpu_spirv_image_shape(type);
	error = drv_gpu_spirv_emit_texture(parser,
					   image,
					   shape,
					   params,
					   param_count,
					   DRV_GPU_IR_TEXTURE_LD,
					   0U,
					   &first);
	if (error != 0)
		return error;

	/* The result names the reply. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], 4U, 0);
	if (record == NULL)
		return EINVAL;
	for (index = 0U; index < 4U; index++)
		record->comp[index] = first + index;

	/* Succeeded: the fetch is lowered. */
	return 0;
}

/*
 * Lowers OpImageQuerySizeLod, OpImageQuerySize (textureSize()) and
 * OpImageQueryLevels (textureQueryLevels()) to the resinfo message, whose
 * reply is the width, the height, the depth (a 3D image's, an array's
 * layers) and the level count at the level asked for (Mesa's TXS); a 1D
 * array's layers are its depth, as the executor makes it a 2D surface.
 */
static int
drv_gpu_spirv_lower_query(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t declared_width;
	int error;
	struct drv_gpu_spirv_id *image;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_spirv_id *record;
	uint32_t scalars[4];
	uint32_t params[DRV_GPU_IR_TEXTURE_MAX_PARAMS];
	uint32_t param_count;
	uint32_t scalar_count;
	uint32_t components;
	uint32_t expected;
	uint32_t level;
	uint32_t shape;
	uint32_t first;
	uint32_t index;
	int buffer;

	/*
	 * The instruction must carry the image, and the level for
	 * OpImageQuerySizeLod.
	 */
	if (opcode == OP_IMAGE_QUERY_SIZE_LOD && count != 5U)
		return EINVAL;
	if (opcode != OP_IMAGE_QUERY_SIZE_LOD && count != 4U)
		return EINVAL;

	/* Resolves the image. */
	image = drv_gpu_spirv_id(parser, word[3]);
	type = drv_gpu_spirv_image_type(parser, image);

	/* With the GHCI features, or a backend that queries it, a texel buffer's size is its element count. */
	buffer = 0;
	if (type != NULL &&
	    type->image_dim == DIM_BUFFER &&
	    opcode == OP_IMAGE_QUERY_SIZE &&
	    (parser->features & (DRV_GPU_SPIRV_FEATURE_STORAGE_IMAGE | DRV_GPU_SPIRV_FEATURE_TEXEL_BUFFER_SIZE)) != 0U)
		buffer = 1;
	if (type == NULL || (type->image_dim > DIM_CUBE && buffer == 0)) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "query of something that is not a "
					     "1D, 2D, 3D or cube image");
		return error;
	}

	/* The level asked for; level 0 without one. */
	if (opcode == OP_IMAGE_QUERY_SIZE_LOD) {
		scalar_count = drv_gpu_spirv_operand(parser, word[4], scalars);
		if (scalar_count != 1U)
			return EINVAL;
		level = scalars[0];
	} else {
		level = drv_gpu_spirv_integer_constant(parser, 0U);
	}

	/*
	 * The result: the level count, or the image's dimensions and its
	 * layers.
	 */
	/*
	 * Reads the width before selecting the matching scalar representation.
	 */
	declared_width = drv_gpu_spirv_int_width(parser, word[1]);
	if (declared_width == 32U) {
		components = drv_gpu_spirv_int_components(parser, word[1]);
	} else {
		components = 0U;
	}

	/* Starts the image-query result width from its non-array dimensions. */
	expected = 1U;
	if (opcode != OP_IMAGE_QUERY_LEVELS && buffer == 0) {
		expected = type->image_dim + 1U;
		if (type->image_dim == DIM_CUBE)
			expected = 2U;
		expected += type->image_arrayed;
	}

	/* Refuses a result of another size. */
	if (components != expected) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "query whose result is not the image's size");
		return error;
	}

	/* Emits the message. */
	param_count = 0U;
	drv_gpu_spirv_texture_param(params, &param_count, level);
	shape = drv_gpu_spirv_image_shape(type);
	error = drv_gpu_spirv_emit_texture(parser,
					   image,
					   shape,
					   params,
					   param_count,
					   DRV_GPU_IR_TEXTURE_RESINFO,
					   0U,
					   &first);
	if (error != 0)
		return error;

	/* The result names the reply. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/*
	 * The level count, or the size with a 1D array's layers from the depth.
	 */
	if (opcode == OP_IMAGE_QUERY_LEVELS) {
		record->comp[0] = first + 3U;
	} else {
		for (index = 0U; index < components; index++)
			record->comp[index] = first + index;
		if (type->image_dim == DIM_1D && type->image_arrayed != 0U)
			record->comp[1] = first + 2U;
	}

	/* Succeeded: the query is lowered. */
	return 0;
}

/*
 * Lowers the derivatives per component: OpDPdx, OpDPdy and their Coarse
 * forms to the coarse differences, OpDPdxFine and OpDPdyFine to the fine
 * ones, and OpFwidth (and its Coarse and Fine forms) to |dx| + |dy| of the
 * same kind, as Mesa lowers it (vtn_alu.c: fabs(ddx) + fabs(ddy)); an
 * unqualified derivative may be coarse (the Vulkan specification), and anv
 * asks for coarse ones.
 */
static int
drv_gpu_spirv_lower_derivative(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	uint32_t operand[4];
	uint32_t operand_count;
	uint32_t components;
	uint32_t index;
	uint32_t across;
	uint32_t down;

	/* The instruction must carry its operand. */
	if (count != 4U)
		return EINVAL;

	/* Only a fragment shader has neighbouring pixels. */
	if (parser->ir->stage != DRV_GPU_STAGE_FRAGMENT) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "derivative outside a fragment shader");
		return error;
	}

	/*
	 * The operand and the result are float scalars or vectors of one size.
	 */
	operand_count = drv_gpu_spirv_operand(parser, word[3], operand);
	components = drv_gpu_spirv_float_components(parser, word[1]);
	if (components == 0U || operand_count != components) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "derivative of something that is "
					     "not a float scalar or vector");
		return error;
	}

	/* Declares the result; its scalars are named below. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/* Lowers each component on its own. */
	for (index = 0U; index < components; index++) {
		/* A derivative along one axis is one difference. */
		if (opcode == OP_DPDX || opcode == OP_DPDX_COARSE) {
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_DDX,
						     operand[index],
						     0U);
			continue;
		}

		/* The fine x derivative takes each row's own difference. */
		if (opcode == OP_DPDX_FINE) {
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_DDX_FINE,
						     operand[index],
						     0U);
			continue;
		}

		/*
		 * The coarse y derivative takes the left column's difference.
		 */
		if (opcode == OP_DPDY || opcode == OP_DPDY_COARSE) {
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_DDY,
						     operand[index],
						     0U);
			continue;
		}

		/* The fine y derivative takes each column's own difference. */
		if (opcode == OP_DPDY_FINE) {
			record->comp[index] =
			    drv_gpu_spirv_emit_value(parser,
						     DRV_GPU_IR_DDY_FINE,
						     operand[index],
						     0U);
			continue;
		}

		/*
		 * The width is the sum of the two differences' magnitudes, fine
		 * ones for OpFwidthFine.
		 */
		if (opcode == OP_FWIDTH_FINE) {
			across = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_DDX_FINE,
							  operand[index],
							  0U);
			down = drv_gpu_spirv_emit_value(parser,
							DRV_GPU_IR_DDY_FINE,
							operand[index],
							0U);
		} else {
			across = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_DDX,
							  operand[index],
							  0U);
			down = drv_gpu_spirv_emit_value(parser,
							DRV_GPU_IR_DDY,
							operand[index],
							0U);
		}

		/* The magnitudes' sum. */
		across = drv_gpu_spirv_emit_value(parser,
						  DRV_GPU_IR_FABS,
						  across,
						  0U);
		down =
		    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_FABS, down, 0U);
		record->comp[index] = drv_gpu_spirv_emit_value(parser,
							       DRV_GPU_IR_FADD,
							       across,
							       down);
	}

	/* Succeeded: the derivative is lowered. */
	return 0;
}

/*
 * Opens a block: finds the predicate of the channels that run it.
 *
 * The entry block runs for every channel.  The merge block of a selection
 * runs for the channels that ran its header, unless a block inside leaked
 * (see struct drv_gpu_spirv_construct); the merge block of a loop runs for the
 * channels that entered the loop; any other block, and a merge block after
 * a leak, runs for the channels of its incoming edges.  A block no edge
 * reaches runs for no channel.  A loop header then runs for the channels
 * still in its loop (see drv_gpu_spirv_loop_open()).
 */
static int
drv_gpu_spirv_lower_label(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_construct *construct;
	struct drv_gpu_spirv_loop *loop;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t predicate;
	uint32_t merge;
	uint32_t continue_target;
	uint32_t index;
	int reached;
	int always;
	int loop_merge;
	int header;

	/* Resolves the label, which must be fresh. */
	record = NULL;
	if (count >= 2U)
		record = drv_gpu_spirv_id(parser, word[1]);
	if (record == NULL || record->kind != ID_NONE)
		return EINVAL;

	/* The block before must have ended with its terminator. */
	if (parser->block != 0U && parser->terminated == 0)
		return EINVAL;

	/*
	 * A merge block of an outer construct before the inner one's is not the
	 * structured order this walk follows.
	 */
	for (index = 0U; index + 1U < parser->depth; index++) {
		if (parser->constructs[index].merge == word[1]) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "merge block before the merge block of a construct "
			    "inside it");
			return error;
		}
	}

	/* After a loop's back edge only its merge block may follow. */
	loop = NULL;
	if (parser->loop_depth != 0U)
		loop = &parser->loops[parser->loop_depth - 1U];
	if (loop != NULL &&
	    loop->closed != 0 &&
	    loop->merge != word[1]) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "block after a loop's back edge "
					     "that is not its merge block");
		return error;
	}

	/* Finds the predicate of the block. */
	loop_merge = 0;
	construct = NULL;
	if (parser->depth != 0U &&
	    parser->constructs[parser->depth - 1U].merge == word[1])
		construct = &parser->constructs[parser->depth - 1U];
	if (parser->block == 0U) {
		/* The entry block. */
		predicate = PREDICATE_ALWAYS;
	} else if (loop != NULL && loop->merge == word[1]) {
		/*
		 * A loop's merge block: every channel that entered the loop is
		 * back.
		 */
		if (loop->closed == 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "loop merge block before the loop's back edge");
			return error;
		}

		/* Restores the predicate of the channels that entered the loop. */
		predicate = loop->entry_predicate;
		error = drv_gpu_spirv_loop_close(parser, opcode, offset);
		if (error != 0)
			return error;
		loop_merge = 1;
		construct = NULL;
	} else if (construct != NULL && construct->leaky == 0) {
		/* Every channel that ran the header is back. */
		predicate = construct->predicate;
	} else {
		/*
		 * The channels of the incoming edges: the or of their
		 * predicates.
		 */
		predicate = NO_VALUE;
		reached = 0;
		always = 0;
		for (index = 0U; index < parser->edge_count; index++) {
			if (parser->edges[index].to != word[1])
				continue;
			reached = 1;
			if (parser->edges[index].predicate ==
			    PREDICATE_ALWAYS) {
				always = 1;
			} else if (predicate == NO_VALUE) {
				predicate = parser->edges[index].predicate;
			} else {
				predicate = drv_gpu_spirv_emit_value(
				    parser,
				    DRV_GPU_IR_OR,
				    predicate,
				    parser->edges[index].predicate);
			}
		}

		/*
		 * An edge every channel takes, or no edge at all: no channel, a
		 * false Boolean.
		 */
		if (always != 0) {
			predicate = PREDICATE_ALWAYS;
		} else if (reached == 0) {
			predicate = drv_gpu_spirv_new_value(parser);
			inst = drv_gpu_spirv_emit(parser,
						  DRV_GPU_IR_BOOL,
						  predicate,
						  0U,
						  0U);
			if (inst != NULL)
				inst->immediate = 0U;
		}
	}

	/* The merge block of a selection closes its construct. */
	if (construct != NULL)
		parser->depth--;

	/*
	 * A block whose terminator follows an OpLoopMerge is a loop header: its
	 * loop opens here.
	 */
	header = drv_gpu_spirv_find_loop_merge(parser,
					       offset + count,
					       &merge,
					       &continue_target);
	if (header != 0) {
		error = drv_gpu_spirv_loop_open(parser,
						word[1],
						merge,
						continue_target,
						&predicate,
						opcode,
						offset);
		if (error != 0)
			return error;
	}

	/* Opens the block. */
	record->kind = ID_LABEL;
	record->comp[0] = predicate;
	parser->block = word[1];
	parser->predicate = predicate;
	parser->terminated = 0;
	parser->pending_merge = NO_VALUE;
	parser->loop_merge_block = loop_merge;

	/*
	 * A block not every channel runs is a skippable region, unless it heads
	 * a loop (its loop begins inside it).
	 */
	if (predicate != PREDICATE_ALWAYS && header == 0)
		drv_gpu_spirv_skip_open(parser);

	/* Succeeded: the block is open. */
	return 0;
}

/*
 * Looks ahead from the first instruction of a block to its terminator for
 * an OpLoopMerge, which makes the block a loop header; reports its merge
 * block and continue target.
 */
static int
drv_gpu_spirv_find_loop_merge(
	struct drv_gpu_spirv_parser *parser,
	uint32_t offset,
	uint32_t *merge,
	uint32_t *continue_target)
{
	const uint32_t *word;
	uint32_t count;
	uint32_t opcode;

	/* Walks the block's instructions up to its terminator. */
	while (offset < parser->words) {
		word = parser->code + offset;
		count = word[0] >> 16;
		opcode = word[0] & 0xFFFFU;

		/*
		 * A malformed instruction ends the look; the body walk reports
		 * it.
		 */
		if (count == 0U || offset + count > parser->words)
			return 0;

		/*
		 * The OpLoopMerge names the loop's merge block and continue
		 * target.
		 */
		if (opcode == OP_LOOP_MERGE && count >= 3U) {
			*merge = word[1];
			*continue_target = word[2];
			return 1;
		}

		/* A terminator or a new label ends the block. */
		if (opcode == OP_BRANCH ||
		    opcode == OP_BRANCH_CONDITIONAL ||
		    opcode == OP_SWITCH ||
		    opcode == OP_RETURN ||
		    opcode == OP_KILL ||
		    opcode == OP_UNREACHABLE ||
		    opcode == OP_LABEL ||
		    opcode == OP_FUNCTION_END)
			return 0;

		/* Advances beyond the inspected loop instruction. */
		offset += count;
	}

	/* Succeeded: the block is not a loop header. */
	return 0;
}

/*
 * Opens a loop at its header: the loop variable of the channels in the
 * loop starts as the channels that enter it, every component of a local or
 * an output that holds a value becomes a loop variable, and the loop's
 * construct opens.  The header then runs for the channels in the loop
 * (`*predicate` becomes that loop variable).  LOOP_BEGIN follows the
 * header's phis (drv_gpu_spirv_loop_begin()).
 */
static int
drv_gpu_spirv_loop_open(
	struct drv_gpu_spirv_parser *parser,
	uint32_t header,
	uint32_t merge,
	uint32_t continue_target,
	uint32_t *predicate,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_loop *loop;
	struct drv_gpu_spirv_construct *construct;
	struct drv_gpu_spirv_id *variable;
	uint32_t *slot;
	uint32_t *marks;
	uint32_t entry;
	uint32_t id;
	uint32_t component;
	uint32_t carried;
	uint32_t held;

	/* Loops nested deeper than the parser follows are refused. */
	if (parser->loop_depth >= MAX_LOOP_DEPTH) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "loops nested too deep");
		return error;
	}

	/* Refuses another selection construct when the fixed construct stack is full. */
	if (parser->depth >= MAX_CONSTRUCT_DEPTH) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "constructs nested too deep");
		return error;
	}

	/* Describes the loop. */
	loop = &parser->loops[parser->loop_depth];
	kern_memset(loop, 0, sizeof(*loop));
	loop->header = header;
	loop->merge = merge;
	loop->continue_target = continue_target;
	loop->entry_predicate = *predicate;
	loop->carried_first = parser->carried_count;

	/*
	 * The channels in the loop start as the channels that enter it, all of
	 * them when every channel does.
	 */
	entry = *predicate;
	if (entry == PREDICATE_ALWAYS) {
		entry = drv_gpu_spirv_shared_constant(parser,
						      &parser->true_value,
						      DRV_GPU_IR_BOOL,
						      BOOL_TRUE_BITS);
	}

	/* Creates the loop-active scalar before any body reader can use it. */
	loop->active = drv_gpu_spirv_move_value(parser, NO_VALUE, entry);

	/* Finds the locals and outputs the loop may write. */
	error = drv_gpu_spirv_loop_stores(parser, offset, merge, &marks);
	if (error != 0)
		return error;

	/* Leaves out the locals no pass reads before it stores them. */
	error = drv_gpu_spirv_loop_own(parser, offset, merge, continue_target, marks);
	if (error != 0) {
		kern_free(marks);
		return error;
	}

	/*
	 * Every component of a local or an output the loop may write becomes a
	 * loop variable, one never stored starting as zero bits (its value is
	 * undefined), so that a pass and the code after the loop read what
	 * the last pass stored.  What the loop does not write keeps its value,
	 * which the loop reads as any value made before it.
	 */
	for (id = 0U; id < parser->bound; id++) {
		variable = &parser->ids[id];
		if (variable->kind != ID_VARIABLE)
			continue;
		if (variable->ptr_kind != PTR_LOCAL &&
		    variable->ptr_kind != PTR_OUTPUT &&
		    variable->ptr_kind != PTR_OUTPUT_BLOCK)
			continue;
		if ((marks[id] & LOOP_STORED) == 0U)
			continue;

		/*
		 * Moves each slot into its loop variable and remembers it.
		 */
		for (component = 0U; component < variable->slot_count;
		     component++) {
			slot = drv_gpu_spirv_variable_slot(parser,
							   variable,
							   component);
			if (slot == NULL)
				continue;
			held = *slot;
			if (held == NO_VALUE) {
				held = drv_gpu_spirv_shared_constant(
				    parser,
				    &parser->zero_value,
				    DRV_GPU_IR_CONST,
				    FLOAT_ZERO_BITS);
			}
			carried =
			    drv_gpu_spirv_move_value(parser, NO_VALUE, held);
			*slot = carried;
			error =
			    drv_gpu_spirv_carry(parser, id, component, carried);
			if (error != 0) {
				kern_free(marks);
				return error;
			}
		}
	}
	kern_free(marks);

	/*
	 * Opens the loop's construct: a break leaves the constructs inside it.
	 */
	construct = &parser->constructs[parser->depth];
	construct->merge = merge;
	construct->predicate = loop->active;
	construct->leaky = 0;
	construct->loop = 1;
	loop->construct = parser->depth;
	parser->depth++;
	parser->loop_depth++;

	/* Succeeded: the header runs for the channels in the loop. */
	*predicate = loop->active;
	return 0;
}

/*
 * Scans a loop's instructions, from its header's label at `offset` to its
 * merge block's label, for the locals and outputs it may write: an
 * instruction other than a load or an access chain that names one, or a
 * pointer into one, as an operand.  A word that only looks like such an id
 * (a literal) makes a variable a loop variable that need not be one, which
 * costs moves but is not wrong.  A loop whose merge block is not found
 * before the function's end may write anything.
 *
 * Returns 0 with *marks, a table of an entry per id (LOOP_STORED on each
 * variable the loop may write) that the caller frees with kern_free(); or
 * ENOMEM.
 */
static int
drv_gpu_spirv_loop_stores(
	struct drv_gpu_spirv_parser *parser,
	uint32_t offset,
	uint32_t merge,
	uint32_t **marks)
{
	const uint32_t *word;
	uint32_t *table;
	uint32_t count;
	uint32_t opcode;
	uint32_t variable;
	uint32_t index;
	uint32_t id;
	int ended;

	/* Allocates the table, nothing marked. */
	table = kern_calloc(parser->bound + 1U, sizeof(*table));
	if (table == NULL)
		return ENOMEM;

	/* Walks the loop's instructions up to its merge block's label. */
	ended = 0;
	while (offset < parser->words) {
		word = parser->code + offset;
		count = word[0] >> 16;
		opcode = word[0] & 0xFFFFU;
		if (count == 0U || offset + count > parser->words)
			break;

		/* The merge block's label ends the loop; the function's end ends the scan. */
		if (opcode == OP_LABEL && count >= 2U && word[1] == merge) {
			ended = 1;
			break;
		}
		if (opcode == OP_FUNCTION_END)
			break;

		/* A load only reads. */
		if (opcode == OP_LOAD) {
			offset += count;
			continue;
		}

		/* An access chain or a copy names its base's variable. */
		if ((opcode == OP_ACCESS_CHAIN ||
		     opcode == OP_IN_BOUNDS_ACCESS_CHAIN ||
		     opcode == OP_PTR_ACCESS_CHAIN ||
		     opcode == OP_IN_BOUNDS_PTR_ACCESS_CHAIN ||
		     opcode == OP_COPY_OBJECT) &&
		    count >= 4U) {
			variable = drv_gpu_spirv_loop_variable(parser, table, word[3]);
			if (word[2] < parser->bound && variable != 0U)
				table[word[2]] = variable;
			offset += count;
			continue;
		}

		/* Any other instruction may write the variables it names. */
		for (index = 1U; index < count; index++) {
			variable = drv_gpu_spirv_loop_variable(parser, table, word[index]);
			if (variable != 0U)
				table[variable - 1U] |= LOOP_STORED;
		}
		offset += count;
	}

	/* Without its merge block the loop may write every variable. */
	if (ended == 0) {
		for (id = 0U; id < parser->bound; id++)
			table[id] |= LOOP_STORED;
	}

	/* Succeeded: the table is the caller's. */
	*marks = table;
	return 0;
}

/*
 * Takes the mark of LOOP_STORED off each local that is the loop's own: one
 * nothing outside the loop's body names, whose first use in the body is a
 * store of the whole local that every channel of the pass runs (it is in no
 * selection or loop inside this one).  Such a local holds nothing a later
 * pass or the code after the loop reads, as one declared in a loop's body
 * does, so it needs no loop variable, which would keep two registers for
 * the whole loop.  A use in the continue construct counts as one outside
 * the body, since a channel may continue before the store; and a local an
 * outer loop carries stays carried, for that loop's end reads it.
 *
 * Returns ENOMEM when the tables of the walk cannot be had.
 */
static int
drv_gpu_spirv_loop_own(
	struct drv_gpu_spirv_parser *parser,
	uint32_t header,
	uint32_t merge,
	uint32_t continue_target,
	uint32_t *marks)
{
	const uint32_t *word;
	uint32_t *root;
	uint32_t *state;
	uint32_t offset;
	uint32_t count;
	uint32_t opcode;
	uint32_t nested;
	uint32_t index;
	int inside;
	int plain;

	/* The local each pointer leads to, and what is found of each local. */
	root = kern_calloc(2U * (size_t)parser->bound, sizeof(*root));
	if (root == NULL)
		return ENOMEM;
	state = root + parser->bound;

	/* Walks the whole module, in and out of the loop's body. */
	nested = 0U;
	inside = 0;
	offset = SPIRV_HEADER_WORDS;
	while (offset < parser->words) {
		word = parser->code + offset;
		count = word[0] >> 16;
		opcode = word[0] & 0xFFFFU;
		if (count == 0U || offset + count > parser->words)
			break;

		/* The body is from the header's label to the continue target's or the merge block's. */
		if (offset == header)
			inside = 1;
		if (opcode == OP_LABEL && count >= 2U) {
			if (word[1] == merge || word[1] == continue_target)
				inside = 0;
			if (word[1] == nested)
				nested = 0U;
		}

		/* A construct inside the loop lasts to its merge block; one inside that ends before it. */
		if ((opcode == OP_SELECTION_MERGE || opcode == OP_LOOP_MERGE) &&
		    count >= 2U &&
		    inside != 0 &&
		    nested == 0U &&
		    word[1] != merge)
			nested = word[1];

		/* Takes the locals the instruction names. */
		plain = 0;
		if (inside != 0 && nested == 0U)
			plain = 1;
		if (inside == 0)
			plain = -1;
		drv_gpu_spirv_loop_use(parser, word, count, opcode, plain, root, state);
		offset += count;
	}

	/* A local an outer loop carries is read at that loop's end. */
	for (index = 0U; index < parser->carried_count; index++)
		state[parser->carried[index].variable] = LOOP_SHARED;

	/* The loop's own locals need no loop variable. */
	for (index = 0U; index < parser->bound; index++) {
		if (state[index] == LOOP_OWN)
			marks[index] &= ~LOOP_STORED;
	}

	/* Succeeded: only what a pass may read from an earlier one is marked. */
	kern_free(root);
	return 0;
}

/*
 * Takes one instruction into the walk of drv_gpu_spirv_loop_own(): `plain`
 * is 1 where every channel of a pass runs it, 0 inside a construct of the
 * body, and -1 outside the body.  The first use of a local decides; a word
 * that only looks like one's id may keep it from being the loop's own,
 * which costs moves but is not wrong.
 */
static void
drv_gpu_spirv_loop_use(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	int plain,
	uint32_t *root,
	uint32_t *state)
{
	uint32_t index;
	uint32_t local;

	/* A local is its own root; one with an initializer is stored outside the loop. */
	if (opcode == OP_VARIABLE && count >= 4U) {
		if (word[3] == SC_FUNCTION && word[2] < parser->bound)
			root[word[2]] = word[2];
		if (count > 4U && word[2] < parser->bound)
			state[word[2]] = LOOP_SHARED;
		return;
	}

	/* A pointer made from another leads to the same local. */
	if ((opcode == OP_ACCESS_CHAIN ||
	     opcode == OP_IN_BOUNDS_ACCESS_CHAIN ||
	     opcode == OP_PTR_ACCESS_CHAIN ||
	     opcode == OP_IN_BOUNDS_PTR_ACCESS_CHAIN ||
	     opcode == OP_COPY_OBJECT) &&
	    count >= 4U &&
	    word[2] < parser->bound &&
	    word[3] < parser->bound)
		root[word[2]] = root[word[3]];

	/* Each local the instruction names, itself or through a pointer. */
	for (index = 1U; index < count; index++) {
		if (word[index] >= parser->bound)
			continue;
		local = root[word[index]];
		if (local == 0U)
			continue;

		/* Outside the body, or before its store, another pass or the code after the loop may see it. */
		if (plain < 0) {
			state[local] = LOOP_SHARED;
		} else if (state[local] == 0U) {
			state[local] = LOOP_SHARED;
			if (plain > 0 && opcode == OP_STORE && index == 1U && word[1] == local)
				state[local] = LOOP_OWN;
		}
	}
}

/*
 * Returns the local or output variable an id names, plus one: the variable
 * itself, a pointer into it made before the loop, or one the loop makes
 * (in `marks`); 0 for any other id.
 */
static uint32_t
drv_gpu_spirv_loop_variable(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *marks,
	uint32_t id)
{
	const struct drv_gpu_spirv_id *record;
	const struct drv_gpu_spirv_id *variable;
	uint32_t target;

	/* An id of the module. */
	if (id >= parser->bound)
		return 0U;

	/* A pointer the loop makes, a variable, or a pointer made before. */
	if ((marks[id] & ~LOOP_STORED) != 0U) {
		target = (marks[id] & ~LOOP_STORED) - 1U;
	} else {
		record = &parser->ids[id];
		if (record->kind == ID_VARIABLE)
			target = id;
		else if (record->kind == ID_POINTER)
			target = record->var;
		else
			return 0U;
	}

	/* Only a local or an output holds slots. */
	if (target >= parser->bound)
		return 0U;
	variable = &parser->ids[target];
	if (variable->kind != ID_VARIABLE)
		return 0U;
	if (variable->ptr_kind != PTR_LOCAL &&
	    variable->ptr_kind != PTR_OUTPUT &&
	    variable->ptr_kind != PTR_OUTPUT_BLOCK)
		return 0U;

	/* Succeeded: the variable plus one. */
	return target + 1U;
}

/*
 * Starts a loop's body: LOOP_BEGIN, after which every IR value is made inside
 * the loop.
 */
static void
drv_gpu_spirv_loop_begin(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_loop *loop)
{
	/* Emits the mark the loop's end jumps back to. */
	(void)drv_gpu_spirv_emit(parser, DRV_GPU_IR_LOOP_BEGIN, 0U, 0U, 0U);

	/* The values made from here on belong to the loop. */
	loop->first_value = parser->ir->value_count;
	loop->begun = 1;

	/* Succeeded: the loop-carried definitions precede their readers. */
	return;
}

/*
 * Lowers OpLoopMerge: the header's loop opened at its label; the operands must
 * agree with it.
 */
static int
drv_gpu_spirv_lower_loop_merge(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_loop *loop;

	/* The instruction names the merge block and the continue target. */
	if (count < 4U)
		return EINVAL;

	/* It belongs to the header of the innermost loop. */
	if (parser->loop_depth == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "OpLoopMerge outside a loop header");
		return error;
	}

	/* Finds the innermost loop whose carried values this block updates. */
	loop = &parser->loops[parser->loop_depth - 1U];
	if (loop->header != parser->block || loop->begun == 0) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "OpLoopMerge outside a loop header");
		return error;
	}

	/* The look-ahead found the same operands. */
	if (word[1] != loop->merge || word[2] != loop->continue_target)
		return EINVAL;

	/* Succeeded: the loop is as its label opened it. */
	return 0;
}

/*
 * Ends a pass of a loop at its back edge: every loop variable takes what
 * the pass leaves it where the channels go round again -- a header phi
 * the value its back edge brings, a local or an output its current value
 * -- and the channels in the loop become the back edge's; LOOP_END then
 * runs the body again for them.  The new values are all made before any
 * loop variable is moved into, since one may be read for another.
 */
static int
drv_gpu_spirv_loop_back_edge(
	struct drv_gpu_spirv_parser *parser,
	uint32_t predicate,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_loop *loop;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *variable;
	struct drv_gpu_spirv_carried *carried;
	uint32_t *slot;
	uint32_t back[4];
	uint32_t updated[MAX_LOOP_PHIS][4];
	uint32_t back_count;
	uint32_t condition;
	uint32_t phi;
	uint32_t component;
	uint32_t index;
	uint32_t current;

	/* A back edge is a loop's: outside every loop the module is malformed. */
	if (parser->loop_depth == 0U)
		return EINVAL;

	/* A loop has one back edge. */
	loop = &parser->loops[parser->loop_depth - 1U];
	if (loop->closed != 0) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "loop with more than one back edge");
		return error;
	}

	/*
	 * The channels that go round again; every channel when the edge has no
	 * condition.
	 */
	condition = predicate;
	if (condition == PREDICATE_ALWAYS) {
		condition = drv_gpu_spirv_shared_constant(parser,
							  &parser->true_value,
							  DRV_GPU_IR_BOOL,
							  BOOL_TRUE_BITS);
	}

	/*
	 * Makes each header phi's new value: the back edge's value where the
	 * channels go round again.
	 */
	for (phi = 0U; phi < loop->phi_count; phi++) {
		record = drv_gpu_spirv_id(parser, loop->phi_result[phi]);
		back_count =
		    drv_gpu_spirv_operand(parser, loop->phi_back[phi], back);
		if (record == NULL || back_count != record->count) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error =
			    drv_gpu_spirv_refuse(parser,
						 opcode,
						 offset,
						 "OpPhi value of another size "
						 "on a loop's back edge");
			return error;
		}

		/* Moves each back-edge scalar into its loop-carried definition. */
		for (component = 0U; component < back_count; component++) {
			updated[phi][component] =
			    drv_gpu_spirv_select_value(parser,
						       condition,
						       back[component],
						       record->comp[component]);
		}
	}

	/* Makes a copy of each carried slot that changed in the pass. */
	for (index = loop->carried_first; index < parser->carried_count;
	     index++) {
		carried = &parser->carried[index];
		variable = &parser->ids[carried->variable];
		slot = drv_gpu_spirv_variable_slot(parser,
						   variable,
						   carried->component);
		if (slot == NULL)
			return EINVAL;
		current = *slot;
		if (current == carried->value)
			continue;
		*slot = drv_gpu_spirv_move_value(parser, NO_VALUE, current);
	}

	/* Moves the phis' new values into their loop variables. */
	for (phi = 0U; phi < loop->phi_count; phi++) {
		record = drv_gpu_spirv_id(parser, loop->phi_result[phi]);
		for (component = 0U; component < record->count; component++) {
			(void)drv_gpu_spirv_move_value(parser,
						       record->comp[component],
						       updated[phi][component]);
		}
	}

	/*
	 * Moves the carried slots' copies into their loop variables, which the
	 * variables hold again.
	 */
	for (index = loop->carried_first; index < parser->carried_count;
	     index++) {
		carried = &parser->carried[index];
		variable = &parser->ids[carried->variable];
		slot = drv_gpu_spirv_variable_slot(parser,
						   variable,
						   carried->component);
		if (slot == NULL)
			return EINVAL;
		current = *slot;
		if (current == carried->value)
			continue;
		(void)drv_gpu_spirv_move_value(parser, carried->value, current);
		*slot = carried->value;
	}

	/* The channels in the loop are the ones that go round again. */
	if (condition != loop->active)
		(void)drv_gpu_spirv_move_value(parser, loop->active, condition);

	/* Ends the pass: the body runs again while a channel is in the loop. */
	(void)drv_gpu_spirv_emit(parser,
				 DRV_GPU_IR_LOOP_END,
				 0U,
				 loop->active,
				 0U);
	loop->closed = 1;

	/* Succeeded: the loop's body is complete. */
	return 0;
}

/*
 * Closes the innermost loop at its merge block: its construct and its
 * carried components are dropped, its value range is kept (a value made in
 * it is not read after it), and the constants it materialized are
 * materialized again when read after it.
 */
static int
drv_gpu_spirv_loop_close(
	struct drv_gpu_spirv_parser *parser,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_loop *loop;
	struct drv_gpu_spirv_id *record;
	uint32_t first;
	uint32_t end;
	uint32_t id;

	/* The loop's construct must be the innermost one left. */
	loop = &parser->loops[parser->loop_depth - 1U];
	if (parser->depth != loop->construct + 1U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "construct inside a loop still "
					     "open at the loop's merge block");
		return error;
	}

	/*
	 * Marks the scalar range that cannot escape a completed loop; it takes
	 * in the ranges of the loops that ended inside this one.
	 */
	first = loop->first_value;
	end = parser->ir->value_count;
	while (parser->closed_count != 0U &&
	       parser->closed[parser->closed_count - 1U].first >= first)
		parser->closed_count--;
	if (parser->closed_count >= parser->closed_capacity) {
		error = drv_gpu_spirv_grow_closed(parser);
		if (error != 0)
			return error;
	}
	parser->closed[parser->closed_count].first = first;
	parser->closed[parser->closed_count].end = end;
	parser->closed_count++;

	/*
	 * A constant first used in the loop is used again as a fresh constant.
	 */
	for (id = 0U; id < parser->bound; id++) {
		record = &parser->ids[id];
		if (record->kind != ID_CONSTANT || record->count == 0U)
			continue;
		if (record->comp[0] >= first && record->comp[0] < end)
			record->count = 0U;
	}

	/* So is a constant the lowering introduced in it. */
	if (parser->zero_value != NO_VALUE &&
	    parser->zero_value >= first &&
	    parser->zero_value < end)
		parser->zero_value = NO_VALUE;
	if (parser->one_value != NO_VALUE &&
	    parser->one_value >= first &&
	    parser->one_value < end)
		parser->one_value = NO_VALUE;
	if (parser->true_value != NO_VALUE &&
	    parser->true_value >= first &&
	    parser->true_value < end)
		parser->true_value = NO_VALUE;
	if (parser->int_16_value != NO_VALUE &&
	    parser->int_16_value >= first &&
	    parser->int_16_value < end)
		parser->int_16_value = NO_VALUE;
	if (parser->int_ffff_value != NO_VALUE &&
	    parser->int_ffff_value >= first &&
	    parser->int_ffff_value < end)
		parser->int_ffff_value = NO_VALUE;

	/* Drops the loop's construct, its carried components and the loop. */
	parser->depth--;
	parser->carried_count = loop->carried_first;
	parser->loop_depth--;

	/* Succeeded: the walk is after the loop. */
	return 0;
}

/* Remembers a component a loop carries, growing the list when it is full. */
static int
drv_gpu_spirv_carry(
	struct drv_gpu_spirv_parser *parser,
	uint32_t variable,
	uint32_t component,
	uint32_t value)
{
	struct drv_gpu_spirv_carried *grown;
	uint32_t capacity;

	/* A full list grows: to 64 entries at first, doubling after. */
	if (parser->carried_count >= parser->carried_capacity) {
		capacity = 64U;
		if (parser->carried_capacity != 0U)
			capacity = parser->carried_capacity * 2U;

		/* Allocates the larger list and moves the entries into it. */
		grown = kern_calloc(capacity, sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		if (parser->carried != NULL) {
			kern_memcpy(grown,
				    parser->carried,
				    parser->carried_count * sizeof(*grown));
			kern_free(parser->carried);
		}

		/* Publishes the larger list. */
		parser->carried = grown;
		parser->carried_capacity = capacity;
	}

	/* Records the component. */
	parser->carried[parser->carried_count].variable = variable;
	parser->carried[parser->carried_count].component = component;
	parser->carried[parser->carried_count].value = value;
	parser->carried_count++;

	/* Succeeded: the loop carries the component. */
	return 0;
}

/*
 * Lowers OpPhi: the value of each incoming edge where that edge's predicate
 * holds.
 *
 * The value of the first edge is taken, and each later edge's value
 * replaces it on that edge's channels; the edges of a block reach disjoint
 * channels, so every channel ends with the value of the edge it came by.
 * A loop header's phi is a loop variable instead (see
 * drv_gpu_spirv_lower_header_phi()); a phi of a loop's merge block is refused,
 * since its edges were taken in different passes of the loop.
 */
static int
drv_gpu_spirv_lower_phi(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_loop *loop;
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t incoming[4];
	uint32_t incoming_count;
	uint32_t components;
	uint32_t predicate;
	uint32_t merged;
	uint32_t component;
	uint32_t index;
	int first;
	int found;

	/* The instruction carries value / parent pairs. */
	if (count < 5U || ((count - 3U) % 2U) != 0U)
		return EINVAL;

	/* A phi of a loop's merge block reads edges of different passes. */
	if (parser->loop_merge_block != 0) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpPhi in a loop's merge block");
		return error;
	}

	/* A loop header's phi carries a value from one pass to the next. */
	if (parser->loop_depth != 0U) {
		loop = &parser->loops[parser->loop_depth - 1U];
		if (loop->header == parser->block && loop->begun == 0) {
			/*
			 * Lowers this instruction while preserving the frontend
			 * refusal report.
			 */
			error = drv_gpu_spirv_lower_header_phi(parser,
							       loop,
							       word,
							       count,
							       opcode,
							       offset);
			if (error != 0)
				return error;

			/*
			 * Succeeded: this instruction has a complete scalar
			 * lowering.
			 */
			return 0;
		}
	}

	/* The result must be a scalar or a vector. */
	components = drv_gpu_spirv_value_components(parser, word[1]);
	if (components == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpPhi of something that is not a scalar / vector");
		return error;
	}

	/* Declares the result; its scalars are named by the selections. */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/*
	 * Merges the incoming values in the order the instruction lists them.
	 */
	first = 1;
	for (index = 3U; index + 1U < count; index += 2U) {
		/*
		 * An edge from a block that never branched here (a block no
		 * channel runs) adds nothing.
		 */
		predicate = drv_gpu_spirv_edge_predicate(parser,
							 word[index + 1U],
							 parser->block,
							 &found);
		if (found == 0)
			continue;

		/*
		 * Resolves the value the edge brings; it may emit a constant.
		 */
		incoming_count =
		    drv_gpu_spirv_operand(parser, word[index], incoming);
		if (incoming_count != components) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error =
			    drv_gpu_spirv_refuse(parser,
						 opcode,
						 offset,
						 "OpPhi value of another size");
			return error;
		}

		/*
		 * The first value is taken as it is; a later one where its
		 * edge's predicate holds.
		 */
		for (component = 0U; component < components; component++) {
			if (first != 0 || predicate == PREDICATE_ALWAYS) {
				record->comp[component] = incoming[component];
				continue;
			}

			/*
			 * Selects the edge's value on its channels, the value
			 * so far elsewhere.
			 */
			merged = drv_gpu_spirv_new_value(parser);
			inst = drv_gpu_spirv_emit(parser,
						  DRV_GPU_IR_SELECT,
						  merged,
						  predicate,
						  incoming[component]);
			if (inst != NULL)
				inst->src[2] = record->comp[component];
			record->comp[component] = merged;
		}

		/*
		 * Every later edge's value is taken where its predicate holds.
		 */
		first = 0;
	}

	/* A phi of a block no edge reaches keeps the first value listed. */
	if (first != 0) {
		incoming_count =
		    drv_gpu_spirv_operand(parser, word[3], incoming);
		if (incoming_count != components) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error =
			    drv_gpu_spirv_refuse(parser,
						 opcode,
						 offset,
						 "OpPhi value of another size");
			return error;
		}

		/* Carries each local component into its loop-header definition. */
		for (component = 0U; component < components; component++)
			record->comp[component] = incoming[component];
	}

	/* Succeeded: the phi names its scalars. */
	return 0;
}

/*
 * Lowers the phi of a loop header: a loop variable per component, moved
 * into from the value of the edge that enters the loop now, and from the
 * value of the back edge at the loop's end (drv_gpu_spirv_loop_back_edge()).
 * The edge into the loop comes from a block already lowered; the back edge
 * from a block of the loop, not lowered yet.
 */
static int
drv_gpu_spirv_lower_header_phi(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_loop *loop,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *parent;
	uint32_t incoming[4];
	uint32_t incoming_count;
	uint32_t components;
	uint32_t back;
	uint32_t index;
	uint32_t component;
	int entered;

	/*
	 * The result must be a scalar or a vector, and the header must have
	 * room for another phi.
	 */
	components = drv_gpu_spirv_value_components(parser, word[1]);
	if (components == 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpPhi of something that is not a scalar / vector");
		return error;
	}

	/* Refuses another header phi when the loop's phi table is full. */
	if (loop->phi_count >= MAX_LOOP_PHIS) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "loop header with more phis than supported");
		return error;
	}

	/*
	 * Declares the result; its scalars are the loop variables made below.
	 */
	record = drv_gpu_spirv_result(parser, word[2], word[1], components, 0);
	if (record == NULL)
		return EINVAL;

	/*
	 * Sorts the edges: the one into the loop gives the value now, the back
	 * edge its id.
	 */
	entered = 0;
	back = NO_VALUE;
	for (index = 3U; index + 1U < count; index += 2U) {
		parent = drv_gpu_spirv_id(parser, word[index + 1U]);
		if (parent == NULL)
			return EINVAL;

		/*
		 * A parent not lowered yet is inside the loop: the back edge.
		 */
		if (parent->kind != ID_LABEL) {
			if (back != NO_VALUE) {
				/*
				 * Records the unsupported instruction in the
				 * caller's diagnostic.
				 */
				error = drv_gpu_spirv_refuse(
				    parser,
				    opcode,
				    offset,
				    "loop header phi with more than one back "
				    "edge");
				return error;
			}

			/* Resolves the back-edge value for the loop-header phi. */
			back = word[index];
			continue;
		}

		/* The edge into the loop; one of them only. */
		if (entered != 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error =
			    drv_gpu_spirv_refuse(parser,
						 opcode,
						 offset,
						 "loop header phi with more "
						 "than one edge into the loop");
			return error;
		}

		/* Resolves the entry-edge scalars before recording their carried definitions. */
		incoming_count =
		    drv_gpu_spirv_operand(parser, word[index], incoming);
		if (incoming_count != components) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error =
			    drv_gpu_spirv_refuse(parser,
						 opcode,
						 offset,
						 "OpPhi value of another size");
			return error;
		}

		/* Records that this phi has an entry edge from outside the loop. */
		entered = 1;
	}

	/* A header phi needs both edges. */
	if (entered == 0 || back == NO_VALUE) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "loop header phi without an edge "
					     "into the loop and a back edge");
		return error;
	}

	/*
	 * Each component becomes a loop variable holding the value that enters
	 * the loop.
	 */
	for (component = 0U; component < components; component++) {
		record->comp[component] =
		    drv_gpu_spirv_move_value(parser,
					     NO_VALUE,
					     incoming[component]);
	}

	/* Remembers the phi for the back edge. */
	loop->phi_result[loop->phi_count] = word[2];
	loop->phi_back[loop->phi_count] = back;
	loop->phi_count++;

	/* Succeeded: the phi is a set of loop variables. */
	return 0;
}

/*
 * Lowers OpBranch: every channel of the block takes the edge; to the loop
 * header it is the back edge.
 */
static int
drv_gpu_spirv_lower_branch(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;

	/* The instruction names its target. */
	if (count != 2U)
		return EINVAL;

	/*
	 * A header needs a conditional branch here: a selection of one way is
	 * not structured.
	 */
	if (parser->pending_merge != NO_VALUE) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "OpSelectionMerge before an OpBranch");
		return error;
	}

	/* A branch to the innermost loop's header ends a pass of the loop. */
	if (parser->loop_depth != 0U &&
	    word[1] == parser->loops[parser->loop_depth - 1U].header) {
		error = drv_gpu_spirv_loop_back_edge(parser,
						     parser->predicate,
						     opcode,
						     offset);
		if (error != 0)
			return error;
		parser->terminated = 1;
		return 0;
	}

	/* Records the edge and ends the block. */
	error = drv_gpu_spirv_edge_add(parser,
				       word[1],
				       parser->predicate,
				       opcode,
				       offset);
	if (error != 0)
		return error;
	parser->terminated = 1;

	/* Succeeded: the edge is recorded. */
	return 0;
}

/*
 * Lowers OpBranchConditional: the true edge for the block's channels where
 * the condition holds, the false edge for the others.  After an
 * OpSelectionMerge the block is a header, and its construct opens here.  An
 * edge to the innermost loop's header is the loop's back edge.
 */
static int
drv_gpu_spirv_lower_branch_conditional(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_construct *construct;
	uint32_t condition[4];
	uint32_t condition_count;
	uint32_t negated;
	uint32_t taken;
	uint32_t other;
	uint32_t header;
	int in_loop;

	/*
	 * The instruction names the condition and both targets; branch weights
	 * may follow.
	 */
	if (count != 4U && count != 6U)
		return EINVAL;

	/* The condition is one Boolean. */
	condition_count = drv_gpu_spirv_operand(parser, word[1], condition);
	if (condition_count != 1U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "branch condition that is not a Boolean scalar");
		return error;
	}

	/*
	 * Notes the innermost loop's header, which a branch may go back to;
	 * outside a loop no target is a header, whatever its id.
	 */
	header = NO_VALUE;
	in_loop = 0;
	if (parser->loop_depth != 0U) {
		header = parser->loops[parser->loop_depth - 1U].header;
		in_loop = 1;
	}

	/*
	 * A header opens its construct before its edges are checked against it.
	 */
	if (parser->pending_merge != NO_VALUE) {
		if (in_loop != 0 && (word[2] == header || word[3] == header)) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "selection header that branches back to its loop's "
			    "header");
			return error;
		}

		/* Refuses a selection whose construct stack exceeds the fixed depth limit. */
		if (parser->depth >= MAX_CONSTRUCT_DEPTH) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "selection constructs nested too deep");
			return error;
		}

		/* Publishes this selection's merge block in the construct stack. */
		construct = &parser->constructs[parser->depth];
		construct->merge = parser->pending_merge;
		construct->predicate = parser->predicate;
		construct->leaky = 0;
		construct->loop = 0;
		parser->depth++;
		parser->pending_merge = NO_VALUE;
	}

	/*
	 * Both targets the same: every channel takes the one edge, and the
	 * block ends.
	 */
	if (word[2] == word[3]) {
		if (in_loop != 0 && word[2] == header) {
			error = drv_gpu_spirv_loop_back_edge(parser,
							     parser->predicate,
							     opcode,
							     offset);
		} else {
			error = drv_gpu_spirv_edge_add(parser,
						       word[2],
						       parser->predicate,
						       opcode,
						       offset);
		}

		/* Reports why the edge could not be recorded. */
		if (error != 0)
			return error;
		parser->terminated = 1;

		/* Succeeded: the one edge is recorded. */
		return 0;
	}

	/*
	 * The channels of the block where the condition holds, and where it
	 * does not.
	 */
	taken = drv_gpu_spirv_predicate_and(parser,
					    parser->predicate,
					    condition[0]);
	negated =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_NOT, condition[0], 0U);
	other = drv_gpu_spirv_predicate_and(parser, parser->predicate, negated);

	/*
	 * The edge that leaves the loop is recorded before the back edge ends
	 * the pass.
	 */
	if (in_loop != 0 && word[2] == header) {
		error = drv_gpu_spirv_edge_add(parser,
					       word[3],
					       other,
					       opcode,
					       offset);
		if (error != 0)
			return error;
		error =
		    drv_gpu_spirv_loop_back_edge(parser, taken, opcode, offset);
	} else if (in_loop != 0 && word[3] == header) {
		error = drv_gpu_spirv_edge_add(parser,
					       word[2],
					       taken,
					       opcode,
					       offset);
		if (error != 0)
			return error;
		error =
		    drv_gpu_spirv_loop_back_edge(parser, other, opcode, offset);
	} else {
		error = drv_gpu_spirv_edge_add(parser,
					       word[2],
					       taken,
					       opcode,
					       offset);
		if (error != 0)
			return error;
		error = drv_gpu_spirv_edge_add(parser,
					       word[3],
					       other,
					       opcode,
					       offset);
	}

	/* Reports why an edge could not be recorded. */
	if (error != 0)
		return error;
	parser->terminated = 1;

	/* Succeeded: both edges are recorded. */
	return 0;
}

/*
 * Lowers OpSwitch: the edge of each case for the block's channels where the
 * selector equals one of the case's literals, and the default's edge for
 * the others.  Several literals of one target make one edge, the or of
 * their conditions, so a phi in the target finds one edge from the block.
 * After an OpSelectionMerge the block is a header, and its construct opens
 * here.  Only a 32-bit integer selector is taken, and no target may be the
 * innermost loop's header.
 */
static int
drv_gpu_spirv_lower_switch(
	struct drv_gpu_spirv_parser *parser,
	const uint32_t *word,
	uint32_t count,
	uint32_t opcode,
	uint32_t offset)
{
	uint32_t source_shape;
	int error;
	struct drv_gpu_spirv_construct *construct;
	struct drv_gpu_spirv_id *selector_record;
	uint32_t selector[4];
	uint32_t selector_count;
	uint32_t matched;
	uint32_t equal;
	uint32_t literal;
	uint32_t target;
	uint32_t condition;
	uint32_t others;
	uint32_t predicate;
	uint32_t header;
	uint32_t index;
	uint32_t later;
	int in_loop;
	int seen;

	/*
	 * The instruction names the selector, the default and pairs of a
	 * literal and a target.
	 */
	if (count < 3U || ((count - 3U) % 2U) != 0U)
		return EINVAL;

	/* The selector is one 32-bit integer, so each literal is one word. */
	selector_record = drv_gpu_spirv_id(parser, word[1]);
	if (selector_record == NULL)
		return EINVAL;
	/* Resolves the declared operand shape before comparing it. */
	source_shape = drv_gpu_spirv_kind_components(parser,
						     selector_record->type,
						     SCALAR_INT);

	/* Requires the shape accepted by this lowering operation. */
	if (source_shape != 1U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpSwitch selector that is not a 32-bit integer scalar");
		return error;
	}

	/* Refuses the next incompatible part of this instruction. */
	/* Resolves the declared operand shape before comparing it. */
	source_shape = drv_gpu_spirv_int_width(parser, selector_record->type);

	/* Requires the shape accepted by this lowering operation. */
	if (source_shape != 32U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpSwitch selector that is not a 32-bit integer scalar");
		return error;
	}

	/* Resolves the switch selector after validating its integer scalar type. */
	selector_count = drv_gpu_spirv_operand(parser, word[1], selector);
	if (selector_count != 1U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(
		    parser,
		    opcode,
		    offset,
		    "OpSwitch selector that is not a 32-bit integer scalar");
		return error;
	}

	/*
	 * No target may be the innermost loop's header: a back edge from a
	 * switch is not lowered.  Outside a loop no target is a header,
	 * whatever its id.
	 */
	header = NO_VALUE;
	in_loop = 0;
	if (parser->loop_depth != 0U) {
		header = parser->loops[parser->loop_depth - 1U].header;
		in_loop = 1;
	}

	/* Refuses the first target that is the header. */
	for (index = 2U; index < count; index += 2U) {
		if (in_loop != 0 && word[index] == header) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "OpSwitch that branches back to its loop's header");
			return error;
		}
	}

	/* A header opens its construct before its edges are recorded. */
	if (parser->pending_merge != NO_VALUE) {
		if (parser->depth >= MAX_CONSTRUCT_DEPTH) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "selection constructs nested too deep");
			return error;
		}

		/* Publishes the switch construct before recording its target edges. */
		construct = &parser->constructs[parser->depth];
		construct->merge = parser->pending_merge;
		construct->predicate = parser->predicate;
		construct->leaky = 0;
		construct->loop = 0;
		parser->depth++;
		parser->pending_merge = NO_VALUE;
	}

	/*
	 * Records the edge of each case target once, for every literal that
	 * names it.
	 */
	matched = NO_VALUE;
	for (index = 3U; index < count; index += 2U) {
		target = word[index + 1U];

		/* A target an earlier pair named has its edge already. */
		seen = 0;
		for (later = 3U; later < index; later += 2U) {
			if (word[later + 1U] == target)
				seen = 1;
		}

		/* Skips a target whose edge was already represented by an earlier case. */
		if (seen)
			continue;

		/* The channels whose selector is any literal of this target. */
		condition = NO_VALUE;
		for (later = index; later < count; later += 2U) {
			if (word[later + 1U] != target)
				continue;
			literal =
			    drv_gpu_spirv_integer_constant(parser, word[later]);
			equal = drv_gpu_spirv_emit_value(parser,
							 DRV_GPU_IR_IEQ,
							 selector[0],
							 literal);
			if (condition == NO_VALUE) {
				condition = equal;
			} else {
				condition =
				    drv_gpu_spirv_emit_value(parser,
							     DRV_GPU_IR_OR,
							     condition,
							     equal);
			}
		}

		/*
		 * The target's channels so far, for the default's complement.
		 */
		if (matched == NO_VALUE) {
			matched = condition;
		} else {
			matched = drv_gpu_spirv_emit_value(parser,
							   DRV_GPU_IR_OR,
							   matched,
							   condition);
		}

		/*
		 * The default taking this target as well adds its channels to
		 * the edge below.
		 */
		if (target == word[2])
			continue;

		/* Records the case's edge. */
		predicate = drv_gpu_spirv_predicate_and(parser,
							parser->predicate,
							condition);
		error = drv_gpu_spirv_edge_add(parser,
					       target,
					       predicate,
					       opcode,
					       offset);
		if (error != 0)
			return error;
	}

	/*
	 * The default's channels: those no literal matched, and those of a case
	 * that shares its target.
	 */
	if (matched == NO_VALUE) {
		predicate = parser->predicate;
	} else {
		others = drv_gpu_spirv_emit_value(parser,
						  DRV_GPU_IR_NOT,
						  matched,
						  0U);
		for (index = 3U; index < count; index += 2U) {
			if (word[index + 1U] != word[2])
				continue;
			literal =
			    drv_gpu_spirv_integer_constant(parser, word[index]);
			equal = drv_gpu_spirv_emit_value(parser,
							 DRV_GPU_IR_IEQ,
							 selector[0],
							 literal);
			others = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_OR,
							  others,
							  equal);
		}

		/* Combines the block predicate with the unmatched switch-case predicate. */
		predicate = drv_gpu_spirv_predicate_and(parser,
							parser->predicate,
							others);
	}

	/* Records the default's edge and ends the block. */
	error =
	    drv_gpu_spirv_edge_add(parser, word[2], predicate, opcode, offset);
	if (error != 0)
		return error;
	parser->terminated = 1;

	/* Succeeded: every edge of the switch is recorded. */
	return 0;
}

/*
 * Lowers OpKill: the block's channels are discarded.
 *
 * The discard does not end them (see the IR KILL channel semantics), so the
 * constructs around do not leak.
 */
static int
drv_gpu_spirv_lower_kill(
	struct drv_gpu_spirv_parser *parser,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	uint32_t condition;

	/* Only a fragment shader discards. */
	if (parser->ir->stage != DRV_GPU_STAGE_FRAGMENT) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error =
		    drv_gpu_spirv_refuse(parser,
					 opcode,
					 offset,
					 "OpKill outside a fragment shader");
		return error;
	}

	/* Discards where the block runs: everywhere when it always does. */
	condition = parser->predicate;
	if (condition == PREDICATE_ALWAYS) {
		condition = drv_gpu_spirv_shared_constant(parser,
							  &parser->true_value,
							  DRV_GPU_IR_BOOL,
							  BOOL_TRUE_BITS);
	}

	/* Emits a discard only for the channels selected by this block. */
	(void)drv_gpu_spirv_emit(parser, DRV_GPU_IR_KILL, 0U, condition, 0U);

	/* The block ends here. */
	parser->terminated = 1;

	/* Succeeded: the discard is lowered. */
	return 0;
}

/*
 * Lowers OpReturn: the block's channels are done.  Inside a construct they
 * leave every open construct without reaching its merge block.  A return
 * inside a loop is refused: the loop's merge block runs for every channel
 * that entered it.
 */
static int
drv_gpu_spirv_lower_return(
	struct drv_gpu_spirv_parser *parser,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	uint32_t index;

	/*
	 * A channel returning from a loop would still reach the loop's merge
	 * block.
	 */
	if (parser->loop_depth != 0U) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "OpReturn inside a loop");
		return error;
	}

	/* Every open construct loses the returning channels. */
	for (index = 0U; index < parser->depth; index++)
		parser->constructs[index].leaky = 1;

	/* From here on a workgroup barrier is refused. */
	parser->returned = 1;

	/* The block ends here. */
	parser->terminated = 1;

	/* Succeeded: the block returns. */
	return 0;
}

/*
 * Records an edge from the current block; an edge to the merge block of an
 * outer construct leaves the constructs inside it without reaching their
 * merge blocks, and they leak, as does an edge to the innermost loop's
 * continue target for the constructs inside the loop.  `opcode` and
 * `offset` name the branch for a refusal.
 */
static int
drv_gpu_spirv_edge_add(
	struct drv_gpu_spirv_parser *parser,
	uint32_t target,
	uint32_t predicate,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *label;
	struct drv_gpu_spirv_loop *loop;
	uint32_t level;
	uint32_t inner;

	/* The edge list has room for two edges per body instruction. */
	if (parser->edge_count >= parser->edge_capacity)
		return EINVAL;

	/* The target must be an id of the module. */
	label = drv_gpu_spirv_id(parser, target);
	if (label == NULL)
		return EINVAL;

	/*
	 * A branch to a block already lowered that is not the loop's header is
	 * not structured.
	 */
	if (label->kind == ID_LABEL) {
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "branch back to an earlier block "
					     "that is not the loop header");
		return error;
	}

	/* Finds the innermost construct the target is the merge of, if any. */
	for (level = parser->depth; level > 0U; level--) {
		if (parser->constructs[level - 1U].merge != target)
			continue;

		/*
		 * The constructs inside that one are left before their merge
		 * blocks.
		 */
		for (inner = level; inner < parser->depth; inner++)
			parser->constructs[inner].leaky = 1;
		break;
	}

	/*
	 * A continue leaves the constructs inside its loop before their merge
	 * blocks.
	 */
	if (parser->loop_depth != 0U) {
		loop = &parser->loops[parser->loop_depth - 1U];
		if (loop->continue_target == target) {
			for (inner = loop->construct + 1U;
			     inner < parser->depth;
			     inner++)
				parser->constructs[inner].leaky = 1;
		}
	}

	/* Records the edge. */
	parser->edges[parser->edge_count].from = parser->block;
	parser->edges[parser->edge_count].to = target;
	parser->edges[parser->edge_count].predicate = predicate;
	parser->edge_count++;

	/* Succeeded: the edge is recorded. */
	return 0;
}

/*
 * Returns the predicate of the edge from one block to another; `found` says
 * whether there is one.
 */
static uint32_t
drv_gpu_spirv_edge_predicate(
	struct drv_gpu_spirv_parser *parser,
	uint32_t from,
	uint32_t to,
	int *found)
{
	uint32_t index;

	/* Looks the edge up. */
	for (index = 0U; index < parser->edge_count; index++) {
		if (parser->edges[index].from == from &&
		    parser->edges[index].to == to) {
			/* Succeeded: the channels that take the edge. */
			*found = 1;
			return parser->edges[index].predicate;
		}
	}

	/* No such edge. */
	*found = 0;
	return NO_VALUE;
}

/* Returns the channels of a predicate where a condition also holds. */
static uint32_t
drv_gpu_spirv_predicate_and(
	struct drv_gpu_spirv_parser *parser,
	uint32_t predicate,
	uint32_t condition)
{
	uint32_t both;

	/* Under no predicate the condition alone decides. */
	if (predicate == PREDICATE_ALWAYS)
		return condition;

	/* Both must hold. */
	both = drv_gpu_spirv_emit_value(parser,
					DRV_GPU_IR_AND,
					predicate,
					condition);

	/* Succeeded: the channels where both hold. */
	return both;
}

/*
 * Returns a value that is `value` where the block's predicate holds and
 * `previous` elsewhere.
 */
static uint32_t
drv_gpu_spirv_predicated_value(
	struct drv_gpu_spirv_parser *parser,
	uint32_t value,
	uint32_t previous)
{
	uint32_t merged;

	/* A block every channel runs replaces the value outright. */
	if (parser->predicate == PREDICATE_ALWAYS)
		return value;

	/* Selects channel by channel. */
	merged = drv_gpu_spirv_select_value(parser,
					    parser->predicate,
					    value,
					    previous);

	/* Succeeded: the merged value. */
	return merged;
}

/*
 * Returns the IR value of a constant the lowering itself introduces (0.0,
 * 1.0 or true), emitting it the first time; `slot` remembers it.  A constant
 * first emitted inside a loop is emitted again after the loop (see
 * drv_gpu_spirv_loop_close()), so every later reader comes after a definition.
 */
static uint32_t
drv_gpu_spirv_shared_constant(
	struct drv_gpu_spirv_parser *parser,
	uint32_t *slot,
	enum drv_gpu_shader_ir_op op,
	uint32_t bits)
{
	struct drv_gpu_shader_ir_inst *inst;

	/* A constant already emitted is shared. */
	if (*slot != NO_VALUE)
		return *slot;

	/* Emits the constant. */
	*slot = drv_gpu_spirv_new_value(parser);
	inst = drv_gpu_spirv_emit(parser, op, *slot, 0U, 0U);
	if (inst != NULL)
		inst->immediate = bits;

	/* Succeeded: the constant's value. */
	return *slot;
}

/*
 * Guards a texture instruction with the predicate of the block it is in: the
 * channels outside the predicate meet its result only in a selection by the
 * predicate (a store, a phi, a later block's edge), so the message is needed
 * for the predicate's channels alone.  A block every channel runs needs no
 * guard.
 */
static void
drv_gpu_spirv_guard(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_shader_ir_inst *inst)
{
	/* Every channel runs the block: the message is needed for all. */
	if (parser->predicate == PREDICATE_ALWAYS)
		return;

	/* The block's predicate, plus one (zero means no guard). */
	inst->guard = parser->predicate + 1U;

	/* Succeeded: the instruction carries its active-channel predicate. */
	return;
}

/*
 * Opens a skippable region at the start of a block: a SKIP_BEGIN on the
 * block's predicate.  Whether the region is really skipped is decided by the
 * backend, which checks the values that leave the skippable region.
 */
static void
drv_gpu_spirv_skip_open(
	struct drv_gpu_spirv_parser *parser)
{
	/* The region starts with the next value. */
	parser->skip_first_value = parser->ir->value_count;
	parser->skip_open = 1;

	/* Marks its start with the block's predicate. */
	(void)drv_gpu_spirv_emit(parser,
				 DRV_GPU_IR_SKIP_BEGIN,
				 0U,
				 parser->predicate,
				 0U);

	/* Succeeded: the skippable region starts under its block predicate. */
	return;
}

/*
 * Closes the open skippable region, if any, with a SKIP_END.  A constant
 * first materialized inside it is materialized again when read after it, as
 * after a loop: when the region is skipped its value is never made.
 */
static void
drv_gpu_spirv_skip_close(
	struct drv_gpu_spirv_parser *parser)
{
	struct drv_gpu_spirv_id *record;
	uint32_t first;
	uint32_t end;
	uint32_t id;

	/* No region is open. */
	if (!parser->skip_open)
		return;

	/* Marks its end. */
	(void)drv_gpu_spirv_emit(parser, DRV_GPU_IR_SKIP_END, 0U, 0U, 0U);
	parser->skip_open = 0;

	/*
	 * A constant first used in the region is used again as a fresh
	 * constant.
	 */
	first = parser->skip_first_value;
	end = parser->ir->value_count;
	for (id = 0U; id < parser->bound; id++) {
		record = &parser->ids[id];
		if (record->kind != ID_CONSTANT || record->count == 0U)
			continue;
		if (record->comp[0] >= first && record->comp[0] < end)
			record->count = 0U;
	}

	/* So is a constant the lowering introduced in it. */
	if (parser->zero_value != NO_VALUE &&
	    parser->zero_value >= first &&
	    parser->zero_value < end)
		parser->zero_value = NO_VALUE;
	if (parser->one_value != NO_VALUE &&
	    parser->one_value >= first &&
	    parser->one_value < end)
		parser->one_value = NO_VALUE;
	if (parser->true_value != NO_VALUE &&
	    parser->true_value >= first &&
	    parser->true_value < end)
		parser->true_value = NO_VALUE;
	if (parser->int_16_value != NO_VALUE &&
	    parser->int_16_value >= first &&
	    parser->int_16_value < end)
		parser->int_16_value = NO_VALUE;
	if (parser->int_ffff_value != NO_VALUE &&
	    parser->int_ffff_value >= first &&
	    parser->int_ffff_value < end)
		parser->int_ffff_value = NO_VALUE;

	/* Succeeded: the skippable region is terminated. */
	return;
}

/* Emits a float constant of the given bits and returns its value. */
static uint32_t
drv_gpu_spirv_float_constant(
	struct drv_gpu_spirv_parser *parser,
	uint32_t bits)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t value;

	/* Emits the constant into a fresh value. */
	value = drv_gpu_spirv_new_value(parser);
	inst = drv_gpu_spirv_emit(parser, DRV_GPU_IR_CONST, value, 0U, 0U);
	if (inst != NULL)
		inst->immediate = bits;

	/* Succeeded: the constant's value. */
	return value;
}

/* Emits a 32-bit integer constant and returns its value. */
static uint32_t
drv_gpu_spirv_integer_constant(
	struct drv_gpu_spirv_parser *parser,
	uint32_t bits)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t value;

	/* Emits the constant into a fresh value. */
	value = drv_gpu_spirv_new_value(parser);
	inst = drv_gpu_spirv_emit(parser, DRV_GPU_IR_ICONST, value, 0U, 0U);
	if (inst != NULL)
		inst->immediate = bits;

	/* Succeeded: the constant's value. */
	return value;
}

/*
 * Emits a selection of `taken` where the Boolean `condition` holds and `other`
 * elsewhere; returns it.
 */
static uint32_t
drv_gpu_spirv_select_value(
	struct drv_gpu_spirv_parser *parser,
	uint32_t condition,
	uint32_t taken,
	uint32_t other)
{
	struct drv_gpu_shader_ir_inst *inst;
	uint32_t merged;

	/*
	 * The selection reads three sources; the third is set after the emit.
	 */
	merged = drv_gpu_spirv_new_value(parser);
	inst = drv_gpu_spirv_emit(parser,
				  DRV_GPU_IR_SELECT,
				  merged,
				  condition,
				  taken);
	if (inst != NULL)
		inst->src[2] = other;

	/* Succeeded: the selected value. */
	return merged;
}

/*
 * Emits a MOVE of `source` into `destination` -- a fresh value when it is
 * NO_VALUE -- and returns the destination.
 */
static uint32_t
drv_gpu_spirv_move_value(
	struct drv_gpu_spirv_parser *parser,
	uint32_t destination,
	uint32_t source)
{
	/* A move into a new loop variable numbers it first. */
	if (destination == NO_VALUE)
		destination = drv_gpu_spirv_new_value(parser);

	/* Moves the bits. */
	(void)drv_gpu_spirv_emit(parser,
				 DRV_GPU_IR_MOVE,
				 destination,
				 source,
				 0U);

	/* Succeeded: the value moved into. */
	return destination;
}

/* Records why the module is refused; the instruction is NOT skipped. */
static int
drv_gpu_spirv_refuse(
	struct drv_gpu_spirv_parser *parser,
	uint32_t opcode,
	uint32_t word_offset,
	const char *reason)
{
	/* Names the refused instruction for the caller's diagnostic. */
	parser->diag.opcode = opcode;
	parser->diag.word_offset = word_offset;
	parser->diag.reason = reason;

	/* Reports valid SPIR-V this parser does not lower. */
	return ENOTSUP;
}

/* Returns the id record, or NULL for an id outside the module's bound. */
static struct drv_gpu_spirv_id *
drv_gpu_spirv_id(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id)
{
	/* An id at or past the bound does not exist. */
	if (id >= parser->bound)
		return NULL;

	/* Succeeded: the id has a record. */
	return &parser->ids[id];
}

/*
 * Makes the member table of `record` hold at least `count` entries, the new
 * ones zero; the entries it held keep their place.  Returns ENOMEM when the
 * larger table cannot be had (the old one is kept then), ENOTSUP when the
 * tables of the module together would hold more entries than the module
 * has words.
 */
static int
drv_gpu_spirv_members_reserve(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	uint32_t count)
{
	struct drv_gpu_spirv_member *grown;
	uint32_t added;

	/* A table already this large is kept. */
	if (count <= record->member_capacity)
		return 0;

	/*
	 * Refuses entries past the module's words: each member a structure or
	 * a composite has is a word of the module.
	 */
	added = count - record->member_capacity;
	if (added > parser->words - parser->member_entries)
		return ENOTSUP;

	/* Allocates the larger table and moves the entries into it. */
	grown = kern_calloc(count, sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	if (record->members != NULL) {
		kern_memcpy(grown,
			    record->members,
			    record->member_capacity * sizeof(*grown));
		kern_free(record->members);
	}

	/* Publishes the larger table and counts its entries in the module's. */
	record->members = grown;
	record->member_capacity = count;
	parser->member_entries += added;

	/* Succeeded: the table holds `count` entries. */
	return 0;
}

/*
 * Returns member `index` of `record`'s table, or an entry of zeros -- no
 * type, no decoration -- for a member the table does not hold, so a reader
 * that names a member of another structure reads nothing rather than past
 * the table.
 */
static const struct drv_gpu_spirv_member *
drv_gpu_spirv_member_of(
	const struct drv_gpu_spirv_id *record,
	uint32_t index)
{
	static const struct drv_gpu_spirv_member absent;

	/* A member past the table has nothing recorded. */
	if (index >= record->member_capacity)
		return &absent;

	/* Succeeded: the member's entry. */
	return &record->members[index];
}

/*
 * Releases the id table and the member and scalar tables its records own.
 */
static void
drv_gpu_spirv_free_ids(
	struct drv_gpu_spirv_parser *parser)
{
	uint32_t id;

	/* Releases each record's member table and a wide value's scalars. */
	for (id = 0U; id < parser->bound; id++) {
		if (parser->ids[id].members != NULL)
			kern_free(parser->ids[id].members);
		if (parser->ids[id].wide != NULL)
			kern_free(parser->ids[id].wide);
	}

	/* Releases the table itself. */
	kern_free(parser->ids);
	parser->ids = NULL;

	/* Succeeded: nothing of the id table is left. */
	return;
}

/*
 * Returns the component count of a scalar or vector type whose scalars are
 * of `scalar` kind (32-bit floats, 32-bit integers or Booleans); 0 for
 * anything else.
 */
static uint32_t
drv_gpu_spirv_kind_components(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id,
	uint32_t scalar)
{
	struct drv_gpu_spirv_id *type;
	uint32_t count;

	/* Resolves the type; a vector counts its elements, a scalar one. */
	type = drv_gpu_spirv_id(parser, type_id);
	if (type == NULL)
		return 0U;
	count = 1U;
	if (type->kind == ID_TYPE_VECTOR) {
		if (type->count < 2U || type->count > 4U)
			return 0U;
		count = type->count;
		type = drv_gpu_spirv_id(parser, type->type);
		if (type == NULL)
			return 0U;
	}

	/*
	 * The scalar must be of the kind asked for: a float of 32 bits, an
	 * integer of 32 or 16 bits (a 16-bit one is carried in a
	 * 32-bit value, its high half undefined; drv_gpu_spirv_extend16() makes
	 * it whole where that matters, and a 16-bit integer never reaches
	 * memory other than a local or a shared one,
	 * drv_gpu_spirv_declare_variable()).
	 */
	if (scalar == SCALAR_FLOAT &&
	    type->kind == ID_TYPE_FLOAT &&
	    type->width == 32U)
		return count;
	if (scalar == SCALAR_INT &&
	    type->kind == ID_TYPE_INT &&
	    (type->width == 32U ||
	    type->width == 16U))
		return count;
	if (scalar == SCALAR_BOOL && type->kind == ID_TYPE_BOOL)
		return count;

	/* Succeeded: another kind of type counts nothing. */
	return 0U;
}

/*
 * Returns the component count of a float scalar or float vector type; 0 for
 * anything else.
 */
static uint32_t
drv_gpu_spirv_float_components(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	uint32_t components;

	/* Counts the floats. */
	components =
	    drv_gpu_spirv_kind_components(parser, type_id, SCALAR_FLOAT);

	/* Succeeded: the float components, or none. */
	return components;
}

/*
 * Returns the component count of an integer scalar or integer vector type; 0
 * for anything else.
 */
static uint32_t
drv_gpu_spirv_int_components(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	uint32_t components;

	/* Counts the integers. */
	components = drv_gpu_spirv_kind_components(parser, type_id, SCALAR_INT);

	/* Succeeded: the integer components, or none. */
	return components;
}

/*
 * Returns the component count of a Boolean scalar or Boolean vector type; 0 for
 * anything else.
 */
static uint32_t
drv_gpu_spirv_bool_components(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	uint32_t components;

	/* Counts the Booleans. */
	components =
	    drv_gpu_spirv_kind_components(parser, type_id, SCALAR_BOOL);

	/* Succeeded: the Boolean components, or none. */
	return components;
}

/*
 * Returns the component count of a float, integer or Boolean scalar or vector
 * type; 0 for anything else.
 */
static uint32_t
drv_gpu_spirv_value_components(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	uint32_t components;

	/* A float type counts its floats. */
	components = drv_gpu_spirv_float_components(parser, type_id);
	if (components != 0U)
		return components;

	/* An integer type counts its integers. */
	components = drv_gpu_spirv_int_components(parser, type_id);
	if (components != 0U)
		return components;

	/*
	 * Succeeded: a Boolean type counts its Booleans, anything else nothing.
	 */
	components = drv_gpu_spirv_bool_components(parser, type_id);
	return components;
}

/*
 * Tells whether a type holds a 16-bit integer anywhere: a scalar, a
 * vector's, a matrix's, an array's, a pointer's pointee or a structure's
 * member.  A type nested past MAX_TYPE_DEPTH, counted from `depth`, is
 * taken to.
 */
static int
drv_gpu_spirv_type_has_int16(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id,
	uint32_t depth)
{
	struct drv_gpu_spirv_id *type;
	int found;

	/* Bounded, and a type of the module. */
	if (depth > MAX_TYPE_DEPTH)
		return 1;
	type = drv_gpu_spirv_declared_type(parser, type_id);
	if (type == NULL)
		return 0;

	/* A type that reaches past the bound from here is taken to. */
	if (depth + type->nesting > MAX_TYPE_DEPTH)
		return 1;

	/* Succeeded: whether a 16-bit integer is anywhere in it. */
	found = drv_gpu_spirv_type_int16_anywhere(parser, type);
	return found;
}

/*
 * Tells whether a declared type holds a 16-bit integer at any depth,
 * remembering the answer in the type: a structure whose members share a
 * type is asked about that type once.
 */
static int
drv_gpu_spirv_type_int16_anywhere(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *type)
{
	struct drv_gpu_spirv_id *part;
	uint32_t index;
	int found;

	/* A type asked about before has its answer. */
	if (type->int16_state == 2U)
		return 1;
	if (type->int16_state == 1U)
		return 0;

	/* Looks for the integer by what the type holds. */
	found = 0;
	switch (type->kind) {
	case ID_TYPE_INT:
		/* A scalar integer is narrow only at this width. */
		if (type->width == 16U)
			found = 1;
		break;

	case ID_TYPE_VECTOR:
	case ID_TYPE_MATRIX:
	case ID_TYPE_ARRAY:
	case ID_TYPE_POINTER:
		/* The one type it is made of, declared before it. */
		part = drv_gpu_spirv_declared_type(parser, type->type);
		if (part != NULL)
			found = drv_gpu_spirv_type_int16_anywhere(parser, part);
		break;

	case ID_TYPE_STRUCT:
		/* Every member, declared before the structure. */
		for (index = 0U; index < type->count && found == 0; index++) {
			part = drv_gpu_spirv_declared_type(parser,
							   type->members[index].type);
			if (part != NULL)
				found = drv_gpu_spirv_type_int16_anywhere(parser, part);
		}
		break;

	default:
		/* No integer in it. */
		break;
	}

	/* Remembers the answer for the next question about the type. */
	type->int16_state = 1U;
	if (found != 0)
		type->int16_state = 2U;

	/* Succeeded: whether the type holds a 16-bit integer. */
	return found;
}

/*
 * Gives the width of an integer scalar or vector type (16 or 32); 0 for any
 * other type.
 */
static uint32_t
drv_gpu_spirv_int_width(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	struct drv_gpu_spirv_id *type;

	/* A vector's scalar. */
	type = drv_gpu_spirv_id(parser, type_id);
	if (type != NULL && type->kind == ID_TYPE_VECTOR)
		type = drv_gpu_spirv_id(parser, type->type);

	/* Succeeded: the integer's width. */
	if (type == NULL || type->kind != ID_TYPE_INT)
		return 0U;
	return type->width;
}

/*
 * Gives the integer width of an operand id's type (16 or 32); 0 for another
 * kind or an unknown id.
 */
static uint32_t
drv_gpu_spirv_operand_int_width(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id)
{
	uint32_t emitted_scalar;
	struct drv_gpu_spirv_id *record;

	/* The id's type. */
	record = drv_gpu_spirv_id(parser, id);
	if (record == NULL)
		return 0U;

	/* Succeeded: its width. */
	emitted_scalar = drv_gpu_spirv_int_width(parser, record->type);

	/*
	 * Preserves the scalar number while the caller handles a latched
	 * refusal.
	 */
	if (parser->error != 0)
		return emitted_scalar;

	/* Succeeded: reports the generated scalar number. */
	return emitted_scalar;
}

/*
 * Makes a 16-bit integer's value whole: its low half sign
 * extended (SHL 16, ASR 16) or zero extended (IAND 0xFFFF), where its high
 * half would change a result.  A 32-bit value is returned as it is.
 */
static uint32_t
drv_gpu_spirv_extend16(
	struct drv_gpu_spirv_parser *parser,
	uint32_t value,
	uint32_t width,
	int is_signed)
{
	uint32_t emitted_scalar;
	uint32_t sixteen;
	uint32_t mask;
	uint32_t shifted;

	/* Only a 16-bit value. */
	if (width != 16U)
		return value;

	/* Zero extended: the low half alone. */
	if (!is_signed) {
		mask = drv_gpu_spirv_shared_constant(parser,
						     &parser->int_ffff_value,
						     DRV_GPU_IR_ICONST,
						     0xFFFFU);

		/* Emits the scalar selected by this lowering operation. */
		emitted_scalar = drv_gpu_spirv_emit_value(parser,
							  DRV_GPU_IR_IAND,
							  value,
							  mask);

		/*
		 * Preserves the scalar number while the caller handles a
		 * latched refusal.
		 */
		if (parser->error != 0)
			return emitted_scalar;

		/* Succeeded: reports the generated scalar number. */
		return emitted_scalar;
	}

	/* Succeeded: sign extended, the low half up and back with its sign. */
	sixteen = drv_gpu_spirv_shared_constant(parser,
						&parser->int_16_value,
						DRV_GPU_IR_ICONST,
						16U);
	shifted =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_SHL, value, sixteen);

	/* Emits the scalar selected by this lowering operation. */
	emitted_scalar =
	    drv_gpu_spirv_emit_value(parser, DRV_GPU_IR_ASR, shifted, sixteen);

	/*
	 * Preserves the scalar number while the caller handles a latched
	 * refusal.
	 */
	if (parser->error != 0)
		return emitted_scalar;

	/* Succeeded: reports the generated scalar number. */
	return emitted_scalar;
}

/*
 * Returns the scalar count of a float matrix type, columns times rows; 0 for
 * anything else.
 */
static uint32_t
drv_gpu_spirv_matrix_components(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	struct drv_gpu_spirv_id *type;
	uint32_t rows;

	/* Resolves the type, which must be a matrix. */
	type = drv_gpu_spirv_id(parser, type_id);
	if (type == NULL || type->kind != ID_TYPE_MATRIX)
		return 0U;

	/* Its columns must be float vectors. */
	rows = drv_gpu_spirv_float_components(parser, type->type);
	if (rows < 2U)
		return 0U;

	/* Succeeded: every scalar of every column. */
	return type->count * rows;
}

/*
 * Returns the scalar count of a float scalar, vector or matrix type; 0 for
 * anything else.
 */
static uint32_t
drv_gpu_spirv_float_components_wide(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	uint32_t components;

	/* A matrix counts its scalars. */
	components = drv_gpu_spirv_matrix_components(parser, type_id);
	if (components != 0U)
		return components;

	/* Succeeded: a float scalar or vector counts its components. */
	components = drv_gpu_spirv_float_components(parser, type_id);
	return components;
}

/*
 * Measures a type made of 32-bit scalars: how many scalars it holds, its
 * aggregates flattened member after member and element after element, and
 * how many interface locations it takes (a scalar or a vector one, a matrix
 * one per column).  Returns ENOTSUP for any other type, one whose arrays
 * and structures nest past MAX_TYPE_DEPTH counted from `depth`, or one
 * larger than the parser follows (see drv_gpu_spirv_type_measure()).
 */
static int
drv_gpu_spirv_type_size(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id,
	uint32_t depth,
	uint32_t *scalars,
	uint32_t *locations)
{
	int error;
	struct drv_gpu_spirv_id *type;

	/* A type nested too deep is not measured. */
	if (depth > MAX_TYPE_DEPTH)
		return ENOTSUP;

	/* Measures the type, or finds its measure. */
	error = drv_gpu_spirv_type_measure(parser, type_id, scalars, locations);
	if (error != 0)
		return ENOTSUP;

	/* Only a constant table may be larger than what a variable or a value holds. */
	if (*scalars > MAX_VARIABLE_SLOTS)
		return ENOTSUP;

	/* Refuses arrays and structures that reach past the bound from here. */
	type = drv_gpu_spirv_id(parser, type_id);
	if (type == NULL || depth + type->measured_depth > MAX_TYPE_DEPTH)
		return ENOTSUP;

	/* Succeeded: the type's scalars and locations. */
	return 0;
}

/*
 * Measures a declared type as drv_gpu_spirv_type_size() does, from no depth,
 * remembering the measure in the type (with how deeply its arrays and
 * structures nest, `measured_depth`), so a structure whose members share a
 * type measures that type once.  An array has from 1 to MAX_TABLE_SCALARS
 * elements, a structure at least one member, and neither more than
 * MAX_TABLE_SCALARS scalars; a structure of no member holds no scalar and
 * is not made of scalars either.  Returns ENOTSUP for a type that is not
 * measured.
 */
static int
drv_gpu_spirv_type_measure(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id,
	uint32_t *scalars,
	uint32_t *locations)
{
	int error;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_spirv_id *part;
	uint32_t part_scalars;
	uint32_t part_locations;
	uint32_t total_scalars;
	uint32_t total_locations;
	uint32_t depth;
	uint32_t components;
	uint32_t member;

	/* Only a declared type is measured. */
	type = drv_gpu_spirv_declared_type(parser, type_id);
	if (type == NULL)
		return ENOTSUP;

	/* A type measured before has its measure. */
	if (type->measured == 2U)
		return ENOTSUP;
	if (type->measured == 1U) {
		*scalars = type->measured_scalars;
		*locations = type->measured_locations;
		return 0;
	}

	/* Until measured below, the type is not made of scalars. */
	type->measured = 2U;
	total_scalars = 0U;
	total_locations = 0U;
	depth = 0U;

	/* Measures by what the type is. */
	components = drv_gpu_spirv_value_components(parser, type_id);
	if (components != 0U) {
		/* A scalar or a vector is one location of its components. */
		total_scalars = components;
		total_locations = 1U;
	} else {
		/* A matrix is a location to a column. */
		components = drv_gpu_spirv_matrix_components(parser, type_id);
		total_scalars = components;
		total_locations = type->count;
	}
	if (components == 0U && type->kind == ID_TYPE_ARRAY) {
		/* An array is its elements, one after another. */
		if (type->length == 0U || type->length > MAX_TABLE_SCALARS)
			return ENOTSUP;
		error = drv_gpu_spirv_type_measure(parser,
						   type->type,
						   &part_scalars,
						   &part_locations);
		if (error != 0)
			return ENOTSUP;
		total_scalars = type->length * part_scalars;
		total_locations = type->length * part_locations;
		if (total_scalars > MAX_TABLE_SCALARS)
			return ENOTSUP;
		part = drv_gpu_spirv_id(parser, type->type);
		depth = part->measured_depth + 1U;
	} else if (components == 0U && type->kind == ID_TYPE_STRUCT) {
		/* A structure is its members in order, one at least. */
		if (type->count == 0U)
			return ENOTSUP;
		total_locations = 0U;
		for (member = 0U; member < type->count; member++) {
			error = drv_gpu_spirv_type_measure(parser,
							   type->members[member].type,
							   &part_scalars,
							   &part_locations);
			if (error != 0)
				return ENOTSUP;

			/* A structure larger than a variable holds is not followed. */
			total_scalars += part_scalars;
			total_locations += part_locations;
			if (total_scalars > MAX_TABLE_SCALARS)
				return ENOTSUP;
			part = drv_gpu_spirv_id(parser, type->members[member].type);
			if (part->measured_depth + 1U > depth)
				depth = part->measured_depth + 1U;
		}
	} else if (components == 0U) {
		/* Anything else is not made of scalars. */
		return ENOTSUP;
	}

	/* Remembers the measure for every later walk of the type. */
	type->measured = 1U;
	type->measured_depth = (uint8_t)depth;
	type->measured_scalars = total_scalars;
	type->measured_locations = total_locations;
	*scalars = total_scalars;
	*locations = total_locations;

	/* Succeeded: the type's scalars and locations. */
	return 0;
}

/*
 * Returns how many scalars a scalar, vector, matrix, array or structure
 * type holds (see drv_gpu_spirv_type_size()); 0 for any other type.
 */
static uint32_t
drv_gpu_spirv_aggregate_scalars(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id)
{
	int error;
	uint32_t scalars;
	uint32_t locations;

	/* Measures the type. */
	error =
	    drv_gpu_spirv_type_size(parser, type_id, 0U, &scalars, &locations);
	if (error != 0)
		return 0U;

	/* Succeeded: the type's scalars. */
	return scalars;
}

/*
 * Selects one part of an aggregate type by a constant index: a structure's
 * member, an array's element, a matrix's column or a vector's component.
 * Reports the part's type, the first of its scalars among the aggregate's
 * (see drv_gpu_spirv_type_size()) and the first of its interface slots, four
 * to a location (see drv_gpu_spirv_io_map()).  Returns EINVAL for an index
 * past the aggregate, ENOTSUP (with the refusal named) for a scalar or a
 * type that is not made of scalars.
 */
static int
drv_gpu_spirv_type_step(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id,
	uint32_t index,
	uint32_t *next_type,
	uint32_t *scalar_offset,
	uint32_t *io_offset,
	uint32_t opcode,
	uint32_t offset)
{
	int error;
	struct drv_gpu_spirv_id *type;
	struct drv_gpu_spirv_id *column;
	uint64_t scalar_place;
	uint64_t io_place;
	uint32_t scalars;
	uint32_t locations;
	uint32_t member;

	/* Resolves the aggregate. */
	type = drv_gpu_spirv_id(parser, type_id);
	if (type == NULL)
		return EINVAL;

	/* Steps by what the aggregate is. */
	switch (type->kind) {
	case ID_TYPE_STRUCT:
		/* A member: after every member before it. */
		if (index >= type->count)
			return EINVAL;
		*scalar_offset = 0U;
		*io_offset = 0U;
		for (member = 0U; member < index; member++) {
			error =
			    drv_gpu_spirv_type_size(parser,
						    type->members[member].type,
						    1U,
						    &scalars,
						    &locations);
			if (error != 0) {
				/*
				 * Records the unsupported instruction in the
				 * caller's diagnostic.
				 */
				error = drv_gpu_spirv_refuse(
				    parser,
				    opcode,
				    offset,
				    "structure with a member that is not made "
				    "of scalars");
				return error;
			}

			/*
			 * Places the selected member after the preceding
			 * members' scalar storage; a member past every scalar a
			 * value or an interface holds is no part of one.
			 */
			*scalar_offset += scalars;
			*io_offset += 4U * locations;
			if (*scalar_offset > MAX_TABLE_SCALARS ||
			    *io_offset > 4U * MAX_TABLE_SCALARS)
				return EINVAL;
		}

		/* The member's type. */
		*next_type = type->members[index].type;
		break;

	case ID_TYPE_ARRAY:
		/* An element: after every element before it. */
		if (type->length == 0U || index >= type->length)
			return EINVAL;
		error = drv_gpu_spirv_type_size(parser,
						type->type,
						1U,
						&scalars,
						&locations);
		if (error != 0) {
			/*
			 * Records the unsupported instruction in the caller's
			 * diagnostic.
			 */
			error = drv_gpu_spirv_refuse(
			    parser,
			    opcode,
			    offset,
			    "array of elements that are not made of scalars");
			return error;
		}

		/*
		 * Locates the selected array element in its contiguous scalar
		 * storage; an element past every scalar a value or an interface
		 * holds is no part of one.
		 */
		scalar_place = (uint64_t)index * scalars;
		io_place = (uint64_t)index * locations * 4U;
		if (scalar_place > MAX_TABLE_SCALARS ||
		    io_place > 4U * MAX_TABLE_SCALARS)
			return EINVAL;
		*scalar_offset = (uint32_t)scalar_place;
		*io_offset = (uint32_t)io_place;
		*next_type = type->type;
		break;

	case ID_TYPE_MATRIX:
		/*
		 * A column: after every column before it, each a location of
		 * its own.
		 */
		column = drv_gpu_spirv_id(parser, type->type);
		if (column == NULL || index >= type->count)
			return EINVAL;
		*scalar_offset = index * column->count;
		*io_offset = 4U * index;
		*next_type = type->type;
		break;

	case ID_TYPE_VECTOR:
		/* A component of the vector's one location. */
		if (index >= type->count)
			return EINVAL;
		*scalar_offset = index;
		*io_offset = index;
		*next_type = type->type;
		break;

	default:
		/*
		 * Records the unsupported instruction in the caller's
		 * diagnostic.
		 */
		error = drv_gpu_spirv_refuse(parser,
					     opcode,
					     offset,
					     "index into a scalar");
		return error;
	}

	/* Succeeded: the part is found. */
	return 0;
}

/*
 * Lists the interface slot of each scalar of a type, four slots to a
 * location, from slot `base` on, in the order drv_gpu_spirv_type_size()
 * flattens the scalars: a vector's components in its one location, a
 * matrix's columns a location each, an array's elements and a structure's
 * members each from the location after the one before.  Returns ENOTSUP for
 * a type that is not made of scalars or has more than `capacity`.
 */
static int
drv_gpu_spirv_io_map(
	struct drv_gpu_spirv_parser *parser,
	uint32_t type_id,
	uint32_t depth,
	uint32_t base,
	uint32_t *map,
	uint32_t *count,
	uint32_t capacity)
{
	int error;
	struct drv_gpu_spirv_id *type;
	uint32_t scalars;
	uint32_t locations;
	uint32_t components;
	uint32_t rows;
	uint32_t index;
	uint32_t row;

	/* A type nested too deep, or not declared, has no slots. */
	if (depth > MAX_TYPE_DEPTH)
		return ENOTSUP;
	type = drv_gpu_spirv_id(parser, type_id);
	if (type == NULL)
		return ENOTSUP;

	/* A scalar or a vector takes the components of its location. */
	components = drv_gpu_spirv_value_components(parser, type_id);
	if (components != 0U) {
		if (*count + components > capacity)
			return ENOTSUP;
		for (index = 0U; index < components; index++) {
			map[*count] = base + index;
			(*count)++;
		}

		/* Succeeded: the vector's slots are listed. */
		return 0;
	}

	/* A matrix takes a location to a column. */
	components = drv_gpu_spirv_matrix_components(parser, type_id);
	if (components != 0U) {
		if (*count + components > capacity)
			return ENOTSUP;
		rows = components / type->count;
		for (index = 0U; index < type->count; index++) {
			for (row = 0U; row < rows; row++) {
				map[*count] = base + 4U * index + row;
				(*count)++;
			}
		}

		/* Succeeded: the matrix's slots are listed. */
		return 0;
	}

	/* An array takes the run of locations of each element in turn. */
	if (type->kind == ID_TYPE_ARRAY) {
		error = drv_gpu_spirv_type_size(parser,
						type->type,
						depth + 1U,
						&scalars,
						&locations);
		if (error != 0 || type->length == 0U)
			return ENOTSUP;
		for (index = 0U; index < type->length; index++) {
			error =
			    drv_gpu_spirv_io_map(parser,
						 type->type,
						 depth + 1U,
						 base + 4U * index * locations,
						 map,
						 count,
						 capacity);
			if (error != 0)
				return error;
		}

		/* Succeeded: the array's slots are listed. */
		return 0;
	}

	/* Anything else but a structure has no slots. */
	if (type->kind != ID_TYPE_STRUCT)
		return ENOTSUP;

	/* A structure takes the run of locations of each member in turn. */
	for (index = 0U; index < type->count; index++) {
		error = drv_gpu_spirv_io_map(parser,
					     type->members[index].type,
					     depth + 1U,
					     base,
					     map,
					     count,
					     capacity);
		if (error != 0)
			return error;
		error = drv_gpu_spirv_type_size(parser,
						type->members[index].type,
						depth + 1U,
						&scalars,
						&locations);
		if (error != 0)
			return error;
		base += 4U * locations;
	}

	/* Succeeded: every scalar has its slot. */
	return 0;
}

/*
 * Gives a local variable or an output `count` slots of the parser's store,
 * each holding nothing yet; the store grows as needed.  Returns ENOMEM, or
 * ENOTSUP for more slots than a variable may have.
 */
static int
drv_gpu_spirv_variable_slots(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *variable,
	uint32_t count)
{
	uint32_t *grown;
	uint32_t capacity;
	uint32_t index;

	/* A variable larger than the parser follows is refused. */
	if (count > MAX_VARIABLE_SLOTS)
		return ENOTSUP;

	/*
	 * A full store grows: to 256 slots at first, doubling after, until the
	 * run fits.
	 */
	if (parser->slot_count + count > parser->slot_capacity) {
		capacity = parser->slot_capacity;
		if (capacity == 0U)
			capacity = MAX_VARIABLE_SLOTS;
		while (capacity < parser->slot_count + count)
			capacity *= 2U;

		/* Allocates the larger store and moves the slots into it. */
		grown = kern_calloc(capacity, sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		if (parser->slots != NULL) {
			kern_memcpy(grown,
				    parser->slots,
				    parser->slot_count * sizeof(*grown));
			kern_free(parser->slots);
		}

		/* Publishes the larger store. */
		parser->slots = grown;
		parser->slot_capacity = capacity;
	}

	/* Takes the run; nothing is stored in it yet. */
	variable->first_slot = parser->slot_count;
	variable->slot_count = count;
	for (index = 0U; index < count; index++)
		parser->slots[parser->slot_count + index] = NO_VALUE;
	parser->slot_count += count;

	/* Succeeded: the variable has its slots. */
	return 0;
}

/*
 * Returns where slot `index` of a variable's run is kept, or NULL for an
 * index past the run.  The address is good until the next variable is
 * given slots.
 */
static uint32_t *
drv_gpu_spirv_variable_slot(struct drv_gpu_spirv_parser *parser,
			    const struct drv_gpu_spirv_id *variable,
			    uint32_t index)
{
	/* An index past the run has no slot. */
	if (index >= variable->slot_count)
		return NULL;

	/* Succeeded: the slot in the store. */
	return &parser->slots[variable->first_slot + index];
}

/* Returns the type id of a value or constant operand; 0 for any other id. */
static uint32_t
drv_gpu_spirv_operand_type(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id)
{
	struct drv_gpu_spirv_id *record;

	/* Resolves the operand. */
	record = drv_gpu_spirv_id(parser, id);
	if (record == NULL)
		return 0U;

	/* Only a value or a constant carries a type here. */
	if (record->kind != ID_VALUE &&
	    record->kind != ID_CONSTANT &&
	    record->kind != ID_CONSTANT_COMPOSITE &&
	    record->kind != ID_CONSTANT_NULL)
		return 0U;

	/* Succeeded: the operand's type. */
	return record->type;
}

/*
 * Returns the integer component count of an operand's type; 0 when it is not an
 * integer scalar or vector.
 */
static uint32_t
drv_gpu_spirv_operand_int_components(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id)
{
	uint32_t type;
	uint32_t components;

	/* Counts the integers of the operand's type. */
	type = drv_gpu_spirv_operand_type(parser, id);
	components = drv_gpu_spirv_int_components(parser, type);

	/* Succeeded: the integer components, or none. */
	return components;
}

/*
 * Returns the float component count of an operand's type; 0 when it is not a
 * float scalar or vector.
 */
static uint32_t
drv_gpu_spirv_operand_float_components(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id)
{
	uint32_t type;
	uint32_t components;

	/* Counts the floats of the operand's type. */
	type = drv_gpu_spirv_operand_type(parser, id);
	components = drv_gpu_spirv_float_components(parser, type);

	/* Succeeded: the float components, or none. */
	return components;
}

/*
 * Reports the shape of an operand: the columns and rows of a matrix, one
 * column of a vector's components, one of one for a scalar; zero columns
 * for anything else.
 */
static void
drv_gpu_spirv_operand_shape(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t *columns,
	uint32_t *rows)
{
	struct drv_gpu_spirv_id *type;
	uint32_t type_id;
	uint32_t components;

	/* Starts with no shape. */
	*columns = 0U;
	*rows = 0U;

	/* Resolves the operand's type. */
	type_id = drv_gpu_spirv_operand_type(parser, id);
	type = drv_gpu_spirv_id(parser, type_id);
	if (type == NULL)
		return;

	/* A matrix has its columns of its column type's rows. */
	if (type->kind == ID_TYPE_MATRIX) {
		*columns = type->count;
		*rows = drv_gpu_spirv_float_components(parser, type->type);
		return;
	}

	/* A scalar or a vector is one column. */
	components = drv_gpu_spirv_value_components(parser, type_id);
	if (components == 0U)
		return;
	*columns = 1U;
	*rows = components;

	/* Succeeded: the operand dimensions are available to its caller. */
	return;
}

/* Appends one IR instruction defining a fresh value and returns that value. */
static uint32_t
drv_gpu_spirv_emit_value(
	struct drv_gpu_spirv_parser *parser,
	enum drv_gpu_shader_ir_op op,
	uint32_t source0,
	uint32_t source1)
{
	uint32_t value;

	/*
	 * Numbers the value, then defines it; a failure is latched by the emit.
	 */
	value = drv_gpu_spirv_new_value(parser);
	(void)drv_gpu_spirv_emit(parser, op, value, source0, source1);

	/* Succeeded: the value the instruction defines. */
	return value;
}

/*
 * Appends one IR instruction and returns it, or NULL (with the error latched).
 */
static struct drv_gpu_shader_ir_inst *
drv_gpu_spirv_emit(
	struct drv_gpu_spirv_parser *parser,
	enum drv_gpu_shader_ir_op op,
	uint32_t dst,
	uint32_t source0,
	uint32_t source1)
{
	struct drv_gpu_shader_ir_inst *inst;
	struct drv_gpu_shader_ir_inst *grown;
	uint32_t capacity;

	/*
	 * A full stream doubles; failing to grow is never a silently shorter
	 * shader.
	 */
	if (parser->ir->instruction_count >= parser->capacity) {
		/*
		 * Refuses a stream past what any shader lowers to: the parse
		 * refuses it past MAX_IR_INSTRUCTIONS after the instruction
		 * anyway.
		 */
		if (parser->capacity >= MAX_IR_STREAM) {
			parser->error = ENOTSUP;
			return NULL;
		}

		/* Allocates the larger stream, no larger than that. */
		capacity = parser->capacity * 2U;
		if (capacity > MAX_IR_STREAM)
			capacity = MAX_IR_STREAM;
		grown = kern_calloc(capacity, sizeof(*grown));
		if (grown == NULL) {
			parser->error = ENOMEM;
			return NULL;
		}

		/* Moves the instructions so far into it and publishes it. */
		kern_memcpy(grown,
			    parser->ir->instructions,
			    parser->ir->instruction_count * sizeof(*grown));
		kern_free(parser->ir->instructions);
		parser->ir->instructions = grown;
		parser->capacity = capacity;
	}

	/* Takes the next slot. */
	inst = &parser->ir->instructions[parser->ir->instruction_count];
	parser->ir->instruction_count++;

	/*
	 * Fills the instruction; the caller sets the operation-specific fields.
	 */
	kern_memset(inst, 0, sizeof(*inst));
	inst->op = op;
	inst->dst = dst;
	inst->src[0] = source0;
	inst->src[1] = source1;

	/* Succeeded: the instruction is part of the stream. */
	return inst;
}

/* Returns a fresh IR scalar value. */
static uint32_t
drv_gpu_spirv_new_value(
	struct drv_gpu_spirv_parser *parser)
{
	uint32_t value;

	/* Values are numbered in order of definition. */
	value = parser->ir->value_count;
	parser->ir->value_count++;

	/* Succeeded: the value is defined by the caller's next instruction. */
	return value;
}

/*
 * Returns the IR scalars of a scalar or vector operand, at most four: see
 * drv_gpu_spirv_operand_wide().  Returns 0 for a matrix.
 */
static uint32_t
drv_gpu_spirv_operand(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t comp[4])
{
	uint32_t wide[MAX_COMPONENTS];
	uint32_t components;
	uint32_t index;

	/* Resolves the operand's scalars. */
	components = drv_gpu_spirv_operand_wide(parser, id, wide);

	/* More than four is a matrix, which this operand is not. */
	if (components > 4U)
		return 0U;

	/* Copies the scalars. */
	for (index = 0U; index < components; index++)
		comp[index] = wide[index];

	/* Succeeded: the operand has this many components. */
	return components;
}

/*
 * Returns the IR scalars of a float, integer or Boolean operand: a value id,
 * a scalar constant (which becomes a CONST, ICONST or BOOL instruction the
 * first time it is used), a vector constant or a matrix constant.  Returns
 * the component count, 0 if the id is none of these, has more scalars than
 * a value of computation holds (MAX_COMPONENTS), or names a value made
 * inside a loop that has ended (which only a loop variable carries out).
 */
static uint32_t
drv_gpu_spirv_operand_wide(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t comp[MAX_COMPONENTS])
{
	uint32_t components;

	/* Takes the operand's scalars, refusing more than the table holds. */
	components = drv_gpu_spirv_operand_scalars(parser,
						   id,
						   comp,
						   MAX_COMPONENTS);
	return components;
}

/*
 * Returns the IR scalars of an operand that may be an array or a structure
 * of up to MAX_VALUE_SCALARS: in `small` when its type has no more than
 * MAX_COMPONENTS, otherwise in a table allocated for them, which `*table`
 * names for the caller to release (NULL when none was allocated).
 * `*scalars` points at whichever holds them.  Returns the count, or 0 as
 * drv_gpu_spirv_operand_scalars() does (or when the table cannot be had).
 */
static uint32_t
drv_gpu_spirv_operand_aggregate(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t small[MAX_COMPONENTS],
	uint32_t **scalars,
	uint32_t **table)
{
	uint32_t size;
	uint32_t components;

	/* An operand that fits a value of computation needs no table. */
	*table = NULL;
	*scalars = small;
	size = drv_gpu_spirv_aggregate_scalars(parser,
					       drv_gpu_spirv_operand_type(parser, id));
	if (size <= MAX_COMPONENTS) {
		components = drv_gpu_spirv_operand_wide(parser, id, small);
		return components;
	}

	/* A larger one has a table as long as its type. */
	if (size > MAX_VALUE_SCALARS)
		return 0U;
	*table = kern_calloc(size, sizeof(**table));
	if (*table == NULL) {
		parser->error = ENOMEM;
		return 0U;
	}
	*scalars = *table;

	/* Takes the scalars into the table. */
	components = drv_gpu_spirv_operand_scalars(parser, id, *table, size);
	return components;
}

/*
 * Returns the IR scalars of an operand as drv_gpu_spirv_operand_wide()
 * does, into a table of `capacity` entries, which may be more than a value
 * of computation holds: an array or a structure value, or a composite
 * constant of one, up to MAX_VALUE_SCALARS.  Returns 0 for an operand of
 * more scalars than `capacity`.
 */
static uint32_t
drv_gpu_spirv_operand_scalars(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t *comp,
	uint32_t capacity)
{
	uint32_t components;

	/* Takes the operand's scalars from the top of any composite. */
	components = drv_gpu_spirv_operand_scalars_at(parser,
						      id,
						      comp,
						      capacity,
						      0U);

	/* Succeeded: the operand's scalars, or 0. */
	return components;
}

/*
 * Returns the IR scalars of an operand as drv_gpu_spirv_operand_scalars()
 * does, `depth` levels down a composite constant.  A composite nests no
 * deeper than its type (drv_gpu_spirv_declare_constant_composite()), so one
 * nested past MAX_DECLARED_TYPE_DEPTH gives 0.
 */
static uint32_t
drv_gpu_spirv_operand_scalars_at(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t *comp,
	uint32_t capacity,
	uint32_t depth)
{
	struct drv_gpu_spirv_id *record;
	struct drv_gpu_spirv_id *constituent;
	const uint32_t *scalars;
	uint32_t constant_comp[MAX_COMPONENTS];
	uint32_t components;
	uint32_t filled;
	uint32_t index;
	int escaped;
	int error;

	/* Resolves the operand, no deeper than a type nests. */
	if (depth > MAX_DECLARED_TYPE_DEPTH)
		return 0U;
	record = drv_gpu_spirv_id(parser, id);
	if (record == NULL)
		return 0U;

	/*
	 * A scalar constant is one scalar, materialized on its first use (an
	 * undefined vector's is that scalar in every component).
	 */
	if (record->kind == ID_CONSTANT) {
		components =
		    drv_gpu_spirv_constant_operand(parser, record, constant_comp);
		if (components > capacity)
			return 0U;
		for (index = 0U; index < components; index++)
			comp[index] = constant_comp[index];
		return components;
	}

	/*
	 * A composite constant is its constituents, each materialized on its
	 * first use.
	 */
	if (record->kind == ID_CONSTANT_COMPOSITE) {
		filled = 0U;
		for (index = 0U; index < record->count; index++) {
			constituent =
			    drv_gpu_spirv_id(parser,
					     record->members[index].type);
			if (constituent == NULL)
				return 0U;
			components = drv_gpu_spirv_operand_scalars_at(
			    parser,
			    record->members[index].type,
			    comp + filled,
			    capacity - filled,
			    depth + 1U);
			if (components == 0U)
				return 0U;
			filled += components;
		}

		/* Succeeded: the composite constant has this many scalars. */
		return filled;
	}

	/* A null aggregate is its type's zeros, as many as a value holds. */
	if (record->kind == ID_CONSTANT_NULL) {
		filled = 0U;
		error = drv_gpu_spirv_null_scalars(parser,
						   record->type,
						   comp,
						   capacity,
						   &filled,
						   0U);
		if (error != 0)
			return 0U;

		/* Succeeded: the null constant has this many scalars. */
		return filled;
	}

	/* Anything else must be a value, no larger than the table. */
	if (record->kind != ID_VALUE)
		return 0U;
	if (record->count > capacity)
		return 0U;

	/* Refuses a value made inside a loop that has ended. */
	scalars = drv_gpu_spirv_value_scalars(record);
	for (index = 0U; index < record->count; index++) {
		escaped = drv_gpu_spirv_escaped(parser, scalars[index]);
		if (escaped != 0)
			return 0U;
		comp[index] = scalars[index];
	}

	/* Succeeded: the operand has this many components. */
	return record->count;
}

/* Reports whether an IR value was made inside a loop that has ended. */
static int
drv_gpu_spirv_escaped(
	struct drv_gpu_spirv_parser *parser,
	uint32_t value)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* The last range that starts at or before the value, by halves (the ranges are in order). */
	low = 0U;
	high = parser->closed_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (parser->closed[middle].first <= value)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The value is made in a closed loop when that range holds it. */
	if (low != 0U && value < parser->closed[low - 1U].end)
		return 1;

	/* Succeeded: the value may be read here. */
	return 0;
}

/* Grows the list of the ended loops' value ranges: to 16 entries at first, doubling after. */
static int
drv_gpu_spirv_grow_closed(
	struct drv_gpu_spirv_parser *parser)
{
	struct drv_gpu_spirv_range *grown;
	uint32_t capacity;

	/* The new capacity. */
	capacity = CLOSED_LOOPS_FIRST;
	if (parser->closed_capacity != 0U)
		capacity = parser->closed_capacity * 2U;

	/* Allocates the larger list and moves the entries into it. */
	grown = kern_calloc(capacity, sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	if (parser->closed != NULL) {
		kern_memcpy(grown,
			    parser->closed,
			    parser->closed_count * sizeof(*grown));
		kern_free(parser->closed);
	}
	parser->closed = grown;
	parser->closed_capacity = capacity;

	/* Succeeded: the list has room. */
	return 0;
}

/*
 * Returns the IR scalar of a float, integer or Boolean scalar constant,
 * emitting it the first time it is used; later uses share its value.
 * Returns 1, or 0 for any other constant.
 */
static uint32_t
drv_gpu_spirv_constant_operand(
	struct drv_gpu_spirv_parser *parser,
	struct drv_gpu_spirv_id *record,
	uint32_t comp[MAX_COMPONENTS])
{
	struct drv_gpu_shader_ir_inst *inst;
	enum drv_gpu_shader_ir_op op;
	uint32_t floats;
	uint32_t integers;
	uint32_t booleans;
	uint32_t components;
	uint32_t index;

	/*
	 * A float constant is a CONST, an integer one an ICONST, a Boolean one
	 * a BOOL.
	 */
	floats = drv_gpu_spirv_float_components(parser, record->type);
	integers = drv_gpu_spirv_int_components(parser, record->type);
	booleans = drv_gpu_spirv_bool_components(parser, record->type);
	if (floats != 0U) {
		op = DRV_GPU_IR_CONST;
		components = floats;
	} else if (integers != 0U) {
		op = DRV_GPU_IR_ICONST;
		components = integers;
	} else if (booleans != 0U) {
		op = DRV_GPU_IR_BOOL;
		components = booleans;
	} else {
		return 0U;
	}

	/* The first use emits the constant; later uses share its value. */
	if (record->comp[0] == NO_VALUE || record->count == 0U) {
		record->comp[0] = drv_gpu_spirv_new_value(parser);
		record->count = 1U;
		inst = drv_gpu_spirv_emit(parser, op, record->comp[0], 0U, 0U);
		if (inst != NULL)
			inst->immediate = record->constant;
	}

	/*
	 * Succeeded: the constant's one scalar, in every component of a vector
	 * (only an undefined value is a vector here).
	 */
	for (index = 0U; index < components; index++)
		comp[index] = record->comp[0];
	return components;
}

/*
 * Declares result id `id` as a value of `count` scalars (at most sixteen):
 * fresh values when `fresh` is nonzero, otherwise left for the caller to
 * name in `comp`.
 */
static struct drv_gpu_spirv_id *
drv_gpu_spirv_result(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t type_id,
	uint32_t count,
	int fresh)
{
	struct drv_gpu_spirv_id *record;

	/* A value of computation: no more scalars than `comp` holds. */
	if (count > MAX_COMPONENTS)
		return NULL;
	record = drv_gpu_spirv_result_wide(parser, id, type_id, count, fresh);
	return record;
}

/*
 * Declares result id `id` as an array or a structure value of `count`
 * scalars, at most MAX_VALUE_SCALARS: past MAX_COMPONENTS they are kept in
 * the record's own table, which the caller names through
 * drv_gpu_spirv_value_scalars().  Otherwise as drv_gpu_spirv_result().
 */
static struct drv_gpu_spirv_id *
drv_gpu_spirv_result_wide(
	struct drv_gpu_spirv_parser *parser,
	uint32_t id,
	uint32_t type_id,
	uint32_t count,
	int fresh)
{
	struct drv_gpu_spirv_id *record;
	uint32_t *scalars;
	uint32_t length;
	uint32_t index;

	/*
	 * SSA: a result id is defined once, with no more scalars than a value
	 * holds.
	 */
	record = drv_gpu_spirv_id(parser, id);
	if (record == NULL || record->kind != ID_NONE)
		return NULL;
	if (count > MAX_VALUE_SCALARS)
		return NULL;

	/*
	 * A value of more scalars than `comp` holds gets a table of its own;
	 * one a lowering declared before and undid (spirv-descriptor.inc) is
	 * released first.
	 */
	if (record->wide != NULL) {
		kern_free(record->wide);
		record->wide = NULL;
	}
	if (count > MAX_COMPONENTS) {
		record->wide = kern_calloc(count, sizeof(*record->wide));
		if (record->wide == NULL) {
			parser->error = ENOMEM;
			return NULL;
		}
	}

	/* Records the value's type and size. */
	record->kind = ID_VALUE;
	record->type = type_id;
	record->count = count;

	/* Numbers each component in order, or leaves it unnamed. */
	for (index = 0U; index < MAX_COMPONENTS; index++)
		record->comp[index] = NO_VALUE;
	scalars = drv_gpu_spirv_value_scalars(record);
	length = count;
	if (length < MAX_COMPONENTS && record->wide == NULL)
		length = MAX_COMPONENTS;
	for (index = 0U; index < length; index++) {
		if (index < count && fresh != 0) {
			scalars[index] = drv_gpu_spirv_new_value(parser);
		} else {
			scalars[index] = NO_VALUE;
		}
	}

	/* Succeeded: the result is declared. */
	return record;
}

/*
 * Returns the table of a value's scalars: its own table when it has more
 * than MAX_COMPONENTS, otherwise `comp`.
 */
static uint32_t *
drv_gpu_spirv_value_scalars(
	struct drv_gpu_spirv_id *record)
{
	/* A wide value keeps its scalars apart. */
	if (record->wide != NULL)
		return record->wide;

	/* Succeeded: the scalars are in the record. */
	return record->comp;
}

/* The compute part of the parser. */
#include "spirv-compute.inc"

/* The check of workgroup barriers in loops. */
#include "spirv-barrier.inc"

/* The group operations of a subgroup. */
#include "spirv-subgroup.inc"

/* The geometry part of the parser. */
#include "spirv-geometry.inc"

/* The storage images, the input attachments and the sample query. */
#include "spirv-image.inc"

/* The inlining of function calls. */
#include "spirv-inline.inc"

/* The math functions and the bit and float-class instructions. */
#include "spirv-math.inc"

/* The arrays of descriptors and OpImageQueryLod. */
#include "spirv-descriptor.inc"

/* The lowering of storage images to storage and uniform buffers. */
#include "spirv-lower-image.inc"

/* The lowering of input attachments to sampled images. */
#include "spirv-lower-input.inc"
