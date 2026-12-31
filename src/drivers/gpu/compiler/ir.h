/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The scalar shader IR shared by the SPIR-V frontend and GPU backends.
 *
 * The IR is SCALAR: every value is 32 bits to a channel -- a float, a 32-bit
 * integer, or a Boolean as all ones (true) or zero (false), which only the
 * comparisons, the logic operations and BOOL define and only the logic
 * operations, SELECT's condition, KILL and LOOP_END read.  A value carries
 * no type; the operation that reads it says how its bits are read.  A
 * SPIR-V vector or matrix is a group of scalars, and the operations that
 * only rearrange components (construct, extract, shuffle, transpose,
 * component access, local store and load) leave no instruction behind --
 * the parser resolves them to the scalars involved.
 *
 * The IR is SSA with one exception: every value is defined once, by an
 * instruction that comes before every reader, except the target of a MOVE,
 * a loop variable, which the parser defines before a loop and again at the
 * loop's end.  Structured control flow is if-converted by the parser: both
 * sides of a selection run for every channel and SELECT keeps, channel by
 * channel, what the side the channel took computed; a discard is KILL of the
 * channels that reach it.  A loop is the instructions between LOOP_BEGIN and
 * LOOP_END, run again as long as LOOP_END's Boolean holds for a channel;
 * the loop variables carry what one pass leaves to the next and to the code
 * after the loop.  A value first defined inside a loop is not read after its
 * LOOP_END: what leaves a loop goes through a loop variable, and a constant
 * needed again after it is made again there.  A backend relies on this when
 * it reuses a value's register after the loop.
 *
 * This header declares types only.
 */

#ifndef DRIVERS_GPU_COMPILER_IR_H
#define DRIVERS_GPU_COMPILER_IR_H

#include <stdint.h>

/*
 * The STORE_OUTPUT location of the Position builtin.
 *
 * It is not a user location, so no located output can collide with it.
 */
#define DRV_GPU_IR_LOCATION_POSITION 0xFFFFFFFFU

/*
 * The STORE_OUTPUT location of the PointSize builtin, component 0: the
 * point width carried by the vertex interface.
 */
#define DRV_GPU_IR_LOCATION_POINT_SIZE 0xFFFFFFFEU

/*
 * The kinds of bound resource (struct drv_gpu_shader_ir_uniform.kind): a
 * combined image sampler, a uniform buffer block whose words the shader
 * reads at constant offsets, or a storage buffer the shader reads and
 * writes in memory at offsets it computes.
 */
#define DRV_GPU_IR_UNIFORM_SAMPLED_IMAGE 1U
#define DRV_GPU_IR_UNIFORM_BLOCK 2U
#define DRV_GPU_IR_UNIFORM_STORAGE 3U

/*
 * The kinds only a parse with the GHCI features makes: a storage image, a
 * storage texel buffer and an input attachment, which IMAGE_READ and
 * IMAGE_WRITE reach (the uniform's `format` and `input_attachment_index`
 * say what they hold).
 */
#define DRV_GPU_IR_UNIFORM_STORAGE_IMAGE 4U
#define DRV_GPU_IR_UNIFORM_TEXEL_BUFFER 5U
#define DRV_GPU_IR_UNIFORM_INPUT_ATTACHMENT 6U

/*
 * The set of the storage buffer a compute shader reads gl_NumWorkGroups
 * from: a uniform of kind DRV_GPU_IR_UNIFORM_STORAGE with this
 * set and binding 0 names three words -- the group counts x, y, z -- that
 * the dispatch places and whose address it delivers like any other storage
 * buffer's.  No descriptor set of a pipeline layout has this number.
 */
#define DRV_GPU_IR_SYSTEM_SET 0xFFFFFFFFU

/*
 * The built-in values of a compute invocation a LOAD_SYSTEM reads, as its
 * `component`: the invocation's place in its workgroup (x, y,
 * z and the linear index) and the workgroup's place in the dispatch.
 */
#define DRV_GPU_IR_SYSTEM_LOCAL_ID_X 0U
#define DRV_GPU_IR_SYSTEM_LOCAL_ID_Y 1U
#define DRV_GPU_IR_SYSTEM_LOCAL_ID_Z 2U
#define DRV_GPU_IR_SYSTEM_LOCAL_INDEX 3U
#define DRV_GPU_IR_SYSTEM_GROUP_ID_X 4U
#define DRV_GPU_IR_SYSTEM_GROUP_ID_Y 5U
#define DRV_GPU_IR_SYSTEM_GROUP_ID_Z 6U

/*
 * The built-in values of a geometry invocation a LOAD_SYSTEM reads:
 * gl_PrimitiveIDIn, the number of the input primitive the channel's
 * invocation runs for, and gl_InvocationID, which of the primitive's
 * invocations it is.
 */
#define DRV_GPU_IR_SYSTEM_PRIMITIVE_ID 7U
#define DRV_GPU_IR_SYSTEM_INVOCATION_ID 8U

/*
 * The view a multiview draw renders (gl_ViewIndex) in a graphics stage.  The
 * driver binds it to a constant before the backend sees the IR
 * (drv_gpu_shader_ir_bind_view()), or the backend reads it from a value
 * the driver sets for each view (a uniform, a constant-bank word).
 */
#define DRV_GPU_IR_SYSTEM_VIEW_INDEX 9U
#define DRV_GPU_IR_SYSTEM_COUNT 10U

/*
 * The operations of an ATOMIC instruction, as its `immediate`: the value
 * numbers of the data port's atomic operations (Mesa brw_eu_defines.h,
 * BRW_AOP_*), retained as stable IR tags. Each backend
 * translates these tags to its own instruction encoding.  An increment and a
 * decrement are ADD and SUB of one.
 */
#define DRV_GPU_IR_ATOMIC_AND 1U
#define DRV_GPU_IR_ATOMIC_OR 2U
#define DRV_GPU_IR_ATOMIC_XOR 3U
#define DRV_GPU_IR_ATOMIC_XCHG 4U
#define DRV_GPU_IR_ATOMIC_ADD 7U
#define DRV_GPU_IR_ATOMIC_SUB 8U
#define DRV_GPU_IR_ATOMIC_SMAX 10U
#define DRV_GPU_IR_ATOMIC_SMIN 11U
#define DRV_GPU_IR_ATOMIC_UMAX 12U
#define DRV_GPU_IR_ATOMIC_UMIN 13U
#define DRV_GPU_IR_ATOMIC_CMPXCHG 14U

/*
 * The `component` of an ATOMIC instruction that is predicated: its last
 * source is the Boolean of the channels that run it.
 */
#define DRV_GPU_IR_ATOMIC_PREDICATED 1U

/*
 * The `location` of an ATOMIC instruction on a word of the workgroup's
 * shared memory rather than of a storage buffer.
 */
#define DRV_GPU_IR_LOCATION_SHARED 0xFFFFFFFDU

/*
 * The location a fragment shader's second colour is stored to: Location 0
 * Index 1, the second source of a dual-source blend.
 */
#define DRV_GPU_IR_LOCATION_SECOND_COLOR 0xFFFFFFFCU

/*
 * The STORE_OUTPUT location of a geometry shader's Layer builtin, component
 * 0: the render target array index of the emitted primitive.
 */
#define DRV_GPU_IR_LOCATION_LAYER 0xFFFFFFFBU

/*
 * The STORE_OUTPUT locations of a fragment shader's FragDepth builtin and of
 * its SampleMask builtin (element 0 of the array, the samples a 32-bit word
 * names), component 0.  Only a parse with the GHCI features makes them.
 */
#define DRV_GPU_IR_LOCATION_FRAG_DEPTH 0xFFFFFFFAU
#define DRV_GPU_IR_LOCATION_SAMPLE_MASK 0xFFFFFFF9U

/*
 * The STORE_OUTPUT location of a fragment shader's FragStencilRefEXT
 * builtin, component 0: the stencil reference, an integer whose low 8 bits
 * the stencil test and write take.  Only a parse with the STENCIL_EXPORT
 * feature makes it.
 */
#define DRV_GPU_IR_LOCATION_FRAG_STENCIL 0xFFFFFFF8U

/*
 * The `immediate` bit of a LOAD_VERTEX_INPUT whose input vertex is chosen
 * at run time: src[0] is then the integer number of the
 * vertex, and the other bits are zero.
 */
#define DRV_GPU_IR_VERTEX_DYNAMIC 0x80000000U

/*
 * The primitives a geometry shader emits, retaining the original IR
 * numeric tags:
 * points, line strips and triangle strips.
 */
#define DRV_GPU_IR_OUTPUT_POINTS 1U
#define DRV_GPU_IR_OUTPUT_LINE_STRIP 3U
#define DRV_GPU_IR_OUTPUT_TRIANGLE_STRIP 5U

/*
 * The most vertices one invocation of a geometry shader may emit (the device
 * reports it as maxGeometryOutputVertices).
 */
#define DRV_GPU_IR_MAX_OUTPUT_VERTICES 256U

/*
 * The most invocations of a geometry shader for each input primitive
 * (Vulkan's least maxGeometryShaderInvocations).
 */
#define DRV_GPU_IR_MAX_GEOMETRY_INVOCATIONS 32U

/*
 * The memory a FENCE orders, and whether it acquires, as bits of its
 * `immediate`; a BARRIER's `immediate` names the fences before it.
 */
#define DRV_GPU_IR_FENCE_GLOBAL 1U
#define DRV_GPU_IR_FENCE_SHARED 2U
#define DRV_GPU_IR_FENCE_ACQUIRE 4U

/*
 * The address space of a LOAD_RAW, STORE_RAW or ATOMIC_RAW, as its
 * `location`: global memory at a device address, the workgroup's shared
 * memory, or the invocation's private memory.
 */
#define DRV_GPU_IR_SPACE_GLOBAL 0U
#define DRV_GPU_IR_SPACE_SHARED 1U
#define DRV_GPU_IR_SPACE_PRIVATE 2U

/*
 * The `immediate` of a LOAD_RAW is its size in bytes (1, 2 or 4) with this
 * bit added when the load must happen even though nothing reads its value;
 * the `immediate` of a STORE_RAW is its size in bytes alone.
 */
#define DRV_GPU_IR_RAW_VOLATILE 0x100U

/*
 * The most bytes of shared memory a workgroup has (the device reports it as
 * maxComputeSharedMemorySize).
 */
#define DRV_GPU_IR_MAX_SHARED_BYTES 16384U

/*
 * The sampler messages of a TEXTURE instruction, numbered as the message
 * type field historically assigned to them. These stable IR tags are
 * translated to vendor messages by each backend; each operation is described
 * with the parameters it takes in order ([ref] is the depth reference of
 * a compare, the coordinate is u [v [r [ai]]]):
 *
 *   SAMPLE           u v r ai                 LD       u v lod r (integers)
 *   SAMPLE_BIAS      bias u v r ai            RESINFO  lod (an integer)
 *   SAMPLE_LOD       lod u v r ai
 *   SAMPLE_COMPARE   ref u v r ai
 *   SAMPLE_DERIVS    u dudx dudy v dvdx dvdy r drdx drdy ai
 *   SAMPLE_BIAS_COMPARE, SAMPLE_LOD_COMPARE   ref bias/lod u v r ai
 *   SAMPLE_DERIV_COMPARE                      ref u dudx dudy ...
 *   GATHER4          u v r ai                 GATHER4_COMPARE  ref u v r ai
 *   LOD              u v r
 *
 * A gather reads level 0 and replies with one channel of the four texels
 * a bilinear filter would weigh, in the order (i0, j1), (i1, j1), (i1, j0),
 * (i0, j0); a compare gather with the four results of the compare.  The
 * channel is DRV_GPU_IR_TEXTURE_CHANNEL() of the instruction's `component`.
 *
 * LOD takes the coordinate without the layer of an array and replies with
 * the level of detail a sample at it in the fragment would use: the first
 * value the level accessed, after the sampler's and the view's clamps, and
 * the second the level the derivatives compute, before any clamp, both
 * relative to the view's base level (OpImageQueryLod, only from a parse with
 * the QUERY_LOD feature).
 *
 * A message may stop after its last parameter that matters; the rest read
 * as zero.
 */
#define DRV_GPU_IR_TEXTURE_SAMPLE 0U
#define DRV_GPU_IR_TEXTURE_SAMPLE_BIAS 1U
#define DRV_GPU_IR_TEXTURE_SAMPLE_LOD 2U
#define DRV_GPU_IR_TEXTURE_SAMPLE_COMPARE 3U
#define DRV_GPU_IR_TEXTURE_SAMPLE_DERIVS 4U
#define DRV_GPU_IR_TEXTURE_SAMPLE_BIAS_COMPARE 5U
#define DRV_GPU_IR_TEXTURE_SAMPLE_LOD_COMPARE 6U
#define DRV_GPU_IR_TEXTURE_LD 7U
#define DRV_GPU_IR_TEXTURE_GATHER4 8U
#define DRV_GPU_IR_TEXTURE_LOD 9U
#define DRV_GPU_IR_TEXTURE_RESINFO 10U

/*
 * The samples of a multisampled image (OpImageQuerySamples), in the reply's
 * first value; its one parameter is zero.  Only a parse with the
 * DRV_GPU_SPIRV_FEATURE_QUERY_SAMPLES feature (the GHCI, Xe and i915 backends)
 * makes it.
 */
#define DRV_GPU_IR_TEXTURE_SAMPLES 11U
#define DRV_GPU_IR_TEXTURE_GATHER4_COMPARE 16U
#define DRV_GPU_IR_TEXTURE_SAMPLE_DERIV_COMPARE 20U

/*
 * The bits of a TEXTURE instruction's `component` that hold the message
 * type, and the channel a gather reads (bits 7:5).
 */
#define DRV_GPU_IR_TEXTURE_MESSAGE_MASK 0x1FU
#define DRV_GPU_IR_TEXTURE_CHANNEL_SHIFT 5U
#define DRV_GPU_IR_TEXTURE_CHANNEL(component) (((component) >> 5) & 0x3U)

/*
 * The shape of the image a TEXTURE instruction reads
 * (struct drv_gpu_shader_ir_inst.image_shape): the kind in bits 3:0 and
 * whether the image is an array.
 *
 * The kind says how many of the message's coordinate parameters are the
 * image's own: u and v for the 2D kind, u, v and r for 3D, and for a cube
 * the direction x, y, z in u, v and r.  The parameter after them is the
 * layer of an array (r after a 2D coordinate, ai after a cube one).  A 1D
 * image is a 2D one a texel high (its v is 0); a texel buffer is fetched
 * as a 1D image; a multisampled 2D image is fetched with the sample as its
 * layer (an array of them, which only a parse with the GHCI features
 * makes: the layer, then the sample).  Zero, the 2D kind of no array, is also the shape of an
 * instruction that was built without one.
 */
#define DRV_GPU_IR_IMAGE_2D 0U
#define DRV_GPU_IR_IMAGE_3D 1U
#define DRV_GPU_IR_IMAGE_CUBE 2U
#define DRV_GPU_IR_IMAGE_BUFFER 3U
#define DRV_GPU_IR_IMAGE_KIND_MASK 0xFU
#define DRV_GPU_IR_IMAGE_ARRAYED 0x10U
#define DRV_GPU_IR_IMAGE_MULTISAMPLED 0x20U

/*
 * The image_shape bit of an ATOMIC on a storage image's texel (only with the
 * GHCI features): src[0] .. src[0] + 2 are the texel's x, y and layer.  The
 * image's kind and ARRAYED bit, as an IMAGE_READ of it has them, are set
 * with it.
 */
#define DRV_GPU_IR_IMAGE_TEXEL 0x40U

/* The most parameters a TEXTURE instruction passes. */
#define DRV_GPU_IR_TEXTURE_MAX_PARAMS 11U

/*
 * The pipeline stage a shader runs in.
 *
 * The parser takes it from the module's entry point; the code generator
 * chooses the payload and the terminating message by it.
 */
enum drv_gpu_shader_stage {
	DRV_GPU_STAGE_VERTEX = 0,
	DRV_GPU_STAGE_FRAGMENT = 1,
	DRV_GPU_STAGE_COMPUTE = 2,
	DRV_GPU_STAGE_GEOMETRY = 3,
	DRV_GPU_STAGE_COUNT = 4
};

/*
 * The operation of one IR instruction.
 *
 * It is the set the vkdemo and mview shaders, the rectangle kernels and the
 * shader tests need; the code generator refuses any other value rather than
 * dropping it.
 */
enum drv_gpu_shader_ir_op {
	DRV_GPU_IR_NOP = 0,

	/* dst = the float whose bits are `immediate`. */
	DRV_GPU_IR_CONST,

	/* dst = input `location`, component `component`. */
	DRV_GPU_IR_LOAD_INPUT,

	/* Output `location` (or POSITION), component `component` = src[0]. */
	DRV_GPU_IR_STORE_OUTPUT,

	/*
	 * dst = the push-constant word at byte offset `immediate`, bit for bit.
	 */
	DRV_GPU_IR_LOAD_PUSH,

	/* dst = src[0] + src[1]. */
	DRV_GPU_IR_FADD,

	/* dst = src[0] - src[1]. */
	DRV_GPU_IR_FSUB,

	/* dst = src[0] * src[1]. */
	DRV_GPU_IR_FMUL,

	/* dst = -src[0]. */
	DRV_GPU_IR_FNEG,

	/* dst = 1 / sqrt(src[0]). */
	DRV_GPU_IR_RSQ,

	/* dst = sin(src[0]). */
	DRV_GPU_IR_SIN,

	/* dst = cos(src[0]). */
	DRV_GPU_IR_COS,

	/*
	 * dst .. dst + 3 = texture(set `location`, binding `immediate`, array
	 * element `element`) at (src[0], src[1]), the level of detail the
	 * pixel's derivatives choose; `component` is the constant texel offset
	 * (u in bits 11:8, v in 7:4, each -8 .. 7), 0 for none.
	 */
	DRV_GPU_IR_SAMPLE,

	/* dst = 1 / src[0]. */
	DRV_GPU_IR_RCP,

	/* dst = sqrt(src[0]). */
	DRV_GPU_IR_SQRT,

	/* dst = 2 ^ src[0]. */
	DRV_GPU_IR_EXP2,

	/* dst = log2(src[0]). */
	DRV_GPU_IR_LOG2,

	/* dst = |src[0]|. */
	DRV_GPU_IR_FABS,

	/* dst = floor(src[0]). */
	DRV_GPU_IR_FLOOR,

	/* dst = src[0] - floor(src[0]). */
	DRV_GPU_IR_FRACT,

	/* dst = the smaller of src[0] and src[1]. */
	DRV_GPU_IR_FMIN,

	/* dst = the larger of src[0] and src[1]. */
	DRV_GPU_IR_FMAX,

	/* dst = the Boolean src[0] < src[1]; false when either is NaN. */
	DRV_GPU_IR_FLT,

	/* dst = the Boolean src[0] >= src[1]; false when either is NaN. */
	DRV_GPU_IR_FGE,

	/* dst = the Boolean src[0] == src[1]; false when either is NaN. */
	DRV_GPU_IR_FEQ,

	/* dst = the Boolean src[0] != src[1]; true when either is NaN. */
	DRV_GPU_IR_FNEU,

	/* dst = the Boolean src[0] and src[1]. */
	DRV_GPU_IR_AND,

	/* dst = the Boolean src[0] or src[1]. */
	DRV_GPU_IR_OR,

	/* dst = the Boolean not src[0]. */
	DRV_GPU_IR_NOT,

	/* dst = the Boolean whose bits are `immediate` (all ones or zero). */
	DRV_GPU_IR_BOOL,

	/*
	 * dst = src[1] where the Boolean src[0] is true, else src[2], bit for
	 * bit.
	 */
	DRV_GPU_IR_SELECT,

	/*
	 * Discards the pixels where the Boolean src[0] is true (fragment only).
	 */
	DRV_GPU_IR_KILL,

	/* dst = src[0] rounded toward zero (a float). */
	DRV_GPU_IR_FTRUNC,

	/* dst = the 32-bit integer whose bits are `immediate`. */
	DRV_GPU_IR_ICONST,

	/*
	 * dst = the word at byte offset `immediate` of uniform block
	 * `location` (an index of the uniform list), bit for bit.
	 */
	DRV_GPU_IR_LOAD_UBO,

	/* dst = src[0] + src[1], integers modulo 2^32. */
	DRV_GPU_IR_IADD,

	/* dst = src[0] - src[1], integers modulo 2^32. */
	DRV_GPU_IR_ISUB,

	/* dst = the low 32 bits of src[0] * src[1]. */
	DRV_GPU_IR_IMUL,

	/* dst = -src[0], an integer modulo 2^32. */
	DRV_GPU_IR_INEG,

	/*
	 * dst = src[0] / src[1], unsigned, rounded toward zero; undefined for a
	 * zero divisor.
	 */
	DRV_GPU_IR_UDIV,

	/* dst = src[0] % src[1], unsigned; undefined for a zero divisor. */
	DRV_GPU_IR_UMOD,

	/* dst = the bitwise and, or, exclusive or of src[0] and src[1]. */
	DRV_GPU_IR_IAND,
	DRV_GPU_IR_IOR,
	DRV_GPU_IR_IXOR,

	/* dst = the bitwise complement of src[0]. */
	DRV_GPU_IR_INOT,

	/*
	 * dst = src[0] shifted left, right logically, right arithmetically by
	 * src[1] (mod 32).
	 */
	DRV_GPU_IR_SHL,
	DRV_GPU_IR_SHR,
	DRV_GPU_IR_ASR,

	/* dst = the float of the signed / unsigned integer src[0]. */
	DRV_GPU_IR_I2F,
	DRV_GPU_IR_U2F,

	/*
	 * dst = the signed / unsigned integer of the float src[0], rounded
	 * toward zero.
	 */
	DRV_GPU_IR_F2I,
	DRV_GPU_IR_F2U,

	/* dst = the Boolean of the signed comparison src[0] <, >= src[1]. */
	DRV_GPU_IR_ILT,
	DRV_GPU_IR_IGE,

	/* dst = the Boolean of the unsigned comparison src[0] <, >= src[1]. */
	DRV_GPU_IR_ULT,
	DRV_GPU_IR_UGE,

	/* dst = the Boolean src[0] == src[1], != src[1], as integers. */
	DRV_GPU_IR_IEQ,
	DRV_GPU_IR_INE,

	/*
	 * dst = src[0], bit for bit.  The only instruction whose destination
	 * may be defined before: a loop variable is moved into before its loop
	 * and again at the loop's end.
	 */
	DRV_GPU_IR_MOVE,

	/* The first instruction of a loop's body. */
	DRV_GPU_IR_LOOP_BEGIN,

	/*
	 * The end of a loop's body: the channels where the Boolean src[0] is
	 * true run the body again; the loop ends when it is false for all.
	 */
	DRV_GPU_IR_LOOP_END,

	/*
	 * dst = src[0] / src[1], signed, rounded toward zero; undefined for a
	 * zero divisor and for the most negative integer divided by -1.
	 */
	DRV_GPU_IR_IDIV,

	/*
	 * dst = src[0] - src[1] * (src[0] / src[1]), signed: the sign of src[0]
	 * (SPIR-V OpSRem).
	 */
	DRV_GPU_IR_IREM,

	/*
	 * dst = src[0] rounded to the nearest integer, a tie to the even one (a
	 * float).
	 */
	DRV_GPU_IR_FROUND_EVEN,

	/*
	 * As SAMPLE, the level of detail the derivatives choose moved by the
	 * bias src[2].
	 */
	DRV_GPU_IR_SAMPLE_BIAS,

	/* As SAMPLE, at the level of detail src[2]. */
	DRV_GPU_IR_SAMPLE_LOD,

	/*
	 * dst = the difference of src[0] across the pixel's 2x2 quad (fragment
	 * only): right minus left, bottom minus top.  DDX and DDY take the
	 * quad's top left pixel's difference for all four (coarse); DDX_FINE
	 * each row's own.
	 */
	DRV_GPU_IR_DDX,
	DRV_GPU_IR_DDX_FINE,
	DRV_GPU_IR_DDY,

	/*
	 * dst = src[0] and src[1] as 16-bit floats, the low half and the high
	 * half.
	 */
	DRV_GPU_IR_PACK_HALF,

	/*
	 * dst = the float of the 16-bit float at bits 16 * `component` + 15 ..
	 * 16 * `component` of src[0].
	 */
	DRV_GPU_IR_UNPACK_HALF,

	/* As DDY, each column's own difference (fine). */
	DRV_GPU_IR_DDY_FINE,

	/*
	 * dst .. dst + 3 = the reply of one sampler message to the image and
	 * sampler at set `location`, binding `immediate`, array element
	 * `element`: the message's
	 * parameters are the src[1] consecutive values from src[0] on, in the
	 * order the message takes them (DRV_GPU_IR_TEXTURE_*); `component` is
	 * the message type (bits 4:0), the channel a gather reads (bits 7:5)
	 * and the constant texel offset of the header (bits 23:8: u in 11:8,
	 * v in 7:4, r in 3:0 of the offset, shifted by 8), no header when the
	 * offset is 0; `image_shape` is the image's shape.
	 */
	DRV_GPU_IR_TEXTURE,

	/*
	 * dst = the word at byte offset src[0] (a value) of storage buffer
	 * `location` (an index of the uniform list), read from memory; with
	 * `component` 1 only where the Boolean src[1] (the predicate of the
	 * block the load is in) holds, the other channels' dst left as it was.
	 */
	DRV_GPU_IR_LOAD_STORAGE,

	/*
	 * The word at byte offset src[0] of storage buffer `location` = src[1],
	 * written to memory; with `component` 1 only where the Boolean src[2]
	 * (the predicate of the block the store is in) holds.
	 */
	DRV_GPU_IR_STORE_STORAGE,

	/*
	 * The start of a skippable block: the instructions up to
	 * the matching SKIP_END are the body of one block whose predicate is
	 * the Boolean src[0]; a thread none of whose channels is in it may jump
	 * over them.  The parser checks that nothing made between the two is
	 * seen afterwards except through a selection or an AND by that
	 * predicate, and turns a pair it cannot prove so into NOPs.
	 */
	DRV_GPU_IR_SKIP_BEGIN,

	/* The end of a skippable block. */
	DRV_GPU_IR_SKIP_END,

	/*
	 * dst = the built-in value `component` (DRV_GPU_IR_SYSTEM_*) of the
	 * channel's compute invocation or geometry invocation.
	 */
	DRV_GPU_IR_LOAD_SYSTEM,

	/*
	 * dst = the value the word at byte offset src[0] of storage buffer
	 * `location` held, which the operation `immediate`
	 * (DRV_GPU_IR_ATOMIC_*) of it and src[1] replaces in one indivisible
	 * step; a compare and exchange writes src[1] only where the word equals
	 * src[2].  The Boolean predicate is the source after the values
	 * (src[2], or src[3] for a compare and exchange) when `component` is
	 * DRV_GPU_IR_ATOMIC_PREDICATED.  The code generator asks the memory for
	 * the old value only when an instruction reads dst.  With the GHCI
	 * features `location` may name a storage image or texel buffer of a
	 * 32-bit integer format, with DRV_GPU_IR_IMAGE_TEXEL in `image_shape`:
	 * src[0] is then the first of three consecutive integers x, y and the
	 * layer of the texel, not a byte offset.
	 */
	DRV_GPU_IR_ATOMIC,

	/*
	 * dst = the bytes of storage buffer `location` its descriptor gives the
	 * shader, the range an OpArrayLength divides.
	 */
	DRV_GPU_IR_STORAGE_SIZE,

	/*
	 * dst = the word at byte offset src[0] of the workgroup's shared
	 * memory; with `component` 1 read only where the Boolean src[1] holds,
	 * the other channels keeping whatever their register held.
	 */
	DRV_GPU_IR_LOAD_SHARED,

	/*
	 * The word at byte offset src[0] of the workgroup's shared memory =
	 * src[1]; with `component` 1 only where the Boolean src[2] holds.
	 */
	DRV_GPU_IR_STORE_SHARED,

	/*
	 * Every invocation of the workgroup waits here until all have come
	 * (a workgroup execution barrier), after the fences `immediate` names
	 * (DRV_GPU_IR_FENCE_*).  Every thread of the group must
	 * reach it the same number of times: the parser refuses one after a
	 * return, and one in loops it cannot tell the invocations of a group
	 * all run the same number of times.
	 */
	DRV_GPU_IR_BARRIER,

	/*
	 * The memory accesses before it are done, and visible to the others
	 * that use the memory, before any after it (a memory fence of the
	 * memory `immediate` names, DRV_GPU_IR_FENCE_*).
	 */
	DRV_GPU_IR_FENCE,

	/*
	 * dst = input `location`, component `component` of one vertex of the
	 * input primitive (geometry only): the vertex `immediate`,
	 * or, when `immediate` is DRV_GPU_IR_VERTEX_DYNAMIC, the vertex whose
	 * number is the integer src[0] (a number past the primitive's vertices
	 * reads something undefined).  The location is a located input's own,
	 * or DRV_GPU_IR_LOCATION_POSITION or DRV_GPU_IR_LOCATION_POINT_SIZE for
	 * gl_in's builtins.  The value is read bit for bit, never interpolated.
	 */
	DRV_GPU_IR_LOAD_VERTEX_INPUT,

	/*
	 * Emits one vertex of the output primitive from what the outputs hold
	 * now (geometry only); with `component` 1 only for the
	 * channels where the Boolean src[0] (the predicate of the block the
	 * emit is in) holds.
	 */
	DRV_GPU_IR_EMIT_VERTEX,

	/*
	 * Ends the output strip the vertices emitted so far make (geometry
	 * only); the next vertex starts a new one.  With
	 * `component` 1 only for the channels where the Boolean src[0] holds.
	 * The parser leaves it out when the output is points.
	 */
	DRV_GPU_IR_END_PRIMITIVE,

	/*
	 * dst .. dst + 3 = the texel of the storage image, storage texel buffer
	 * or input attachment `location` (an index of the uniform list): its
	 * parameters are the src[1] consecutive integers from src[0] -- x, y
	 * and the layer or a 3D image's z as the image has them (an input
	 * attachment: the offset dx, dy from the fragment's own pixel, then the
	 * sample of a multisampled one); with `component` 1 only where the
	 * Boolean src[2] holds, the other channels' dst left as they were.  The
	 * components the image's format lacks read (0, 0, 0, 1).  Only a parse
	 * with the GHCI features makes it.
	 */
	DRV_GPU_IR_IMAGE_READ,

	/*
	 * The texel of the storage image or storage texel buffer `location` at
	 * the src[1] consecutive integers from src[0] (as IMAGE_READ) = the four
	 * consecutive values from src[2], converted to the image's format; with
	 * `component` 1 only where the Boolean src[3] holds.  Only a parse with
	 * the GHCI features makes it.
	 */
	DRV_GPU_IR_IMAGE_WRITE,

	/*
	 * dst = the word at byte offset `immediate` plus src[0] (an integer
	 * value, which may differ from channel to channel) of uniform block
	 * `location` (an index of the uniform list), read from memory, bit for
	 * bit; the block's range in the uniform list covers every word it may
	 * read.  Only a parse with DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS
	 * emits it.
	 */
	DRV_GPU_IR_LOAD_UBO_INDIRECT,

	/*
	 * The raw memory accesses of a compute kernel that computes its own
	 * addresses: LOAD_RAW, STORE_RAW and ATOMIC_RAW.  Their operands are
	 * laid out alike.
	 *
	 * `location` is the address space (DRV_GPU_IR_SPACE_*).
	 *
	 * src[0] and src[1] are always the address pair.  In the global space
	 * src[0] is the low word and src[1] the high word of a device address;
	 * on a device of 32-bit addresses src[1] is a zero ICONST.  In the
	 * shared and the private space src[0] is the byte offset in the
	 * workgroup's shared memory or in the invocation's private memory and
	 * src[1] is a zero ICONST, which a backend does not read.  The address
	 * is a multiple of the access's size.
	 *
	 * The values follow at src[2] and, for a compare and exchange, src[3],
	 * in every space.  With `component` 1 the access is predicated: one
	 * more source, the last, is the Boolean of the channels that run it.  A
	 * channel where it is false touches no memory and faults on no address,
	 * and its dst is undefined.  So the sources number 2 for a LOAD_RAW, 3
	 * for a STORE_RAW, 3 for an ATOMIC_RAW (4 for a compare and exchange),
	 * and one more when predicated, whatever the space.
	 *
	 * The accesses happen in the order of the instructions; an acquire or a
	 * release is a FENCE before or after the access.
	 */

	/*
	 * dst = the bytes at the address (the size is in `immediate`, see
	 * DRV_GPU_IR_RAW_VOLATILE), zero-extended.
	 */
	DRV_GPU_IR_LOAD_RAW,

	/*
	 * The `immediate` bytes at the address = the low bytes of src[2]; no
	 * byte beside them changes, even while other channels or threads write
	 * them.
	 */
	DRV_GPU_IR_STORE_RAW,

	/*
	 * dst = the 32-bit word the address held, which the operation
	 * `immediate` (DRV_GPU_IR_ATOMIC_*) of it and src[2] replaces in one
	 * indivisible step; a compare and exchange writes src[2] only where the
	 * word equals src[3].
	 */
	DRV_GPU_IR_ATOMIC_RAW,

	/* The number of operations above; it is not an operation of its own. */
	DRV_GPU_IR_OP_COUNT
};

/*
 * One input or output location of a shader's interface.
 *
 * The parser records one per location a located interface variable takes
 * (an array or a block several); the list lives as long as the IR that owns
 * it.
 */
struct drv_gpu_shader_ir_io {
	uint32_t location;
	uint32_t components;
	uint32_t type;

	/*
	 * Nonzero for a Flat input: the draw sets it up as the provoking
	 * vertex's value.
	 */
	uint32_t flat;

	/*
	 * Nonzero for a NoPerspective input: interpolated linearly in screen
	 * space.
	 */
	uint32_t noperspective;

	/*
	 * Nonzero for a Centroid input: interpolated at a point of the pixel
	 * the primitive covers.  Only a parse with the GHCI features records it;
	 * with one sample per pixel the centre is that point.
	 */
	uint32_t centroid;
};

/*
 * One bound resource of a shader: a sampled image or a uniform block.
 *
 * Each backend assigns the sampled images to its own sampler resources.
 * A uniform block records
 * the bytes [offset, offset + size) the shader reads of it, which the draw
 * delivers with the push constants.
 *
 * A binding that is an array of descriptors (only from a parse with the
 * SAMPLER_ARRAYS or BUFFER_ARRAYS feature) is one uniform per element, in
 * the order of the elements, each with its `element`; the elements are
 * listed whether the shader reads them or not.
 */
struct drv_gpu_shader_ir_uniform {
	uint32_t set;
	uint32_t binding;

	/*
	 * The element of the binding's array of descriptors the uniform is;
	 * zero for a binding that is not an array.
	 */
	uint32_t element;
	uint32_t kind;
	uint32_t offset;
	uint32_t size;

	/*
	 * A storage image or texel buffer: the VkFormat its SPIR-V image format
	 * names; an input attachment: its InputAttachmentIndex, and whether it
	 * is multisampled.  Zero for the other kinds.
	 */
	uint32_t format;
	uint32_t input_attachment_index;
	uint32_t multisampled;
};

/*
 * One instruction on scalar values.
 *
 * Sources name values defined by earlier instructions; which of the fields
 * mean something is stated by the operation.
 */
struct drv_gpu_shader_ir_inst {
	enum drv_gpu_shader_ir_op op;
	uint32_t dst;

	/* A predicated raw compare and exchange reads the most: an address pair, two values and the predicate. */
	uint32_t src[5];
	uint32_t immediate;
	uint32_t location;
	uint32_t component;

	/*
	 * A texture instruction (SAMPLE, SAMPLE_BIAS, SAMPLE_LOD, TEXTURE):
	 * the Boolean of the channels whose result is used, plus one; zero
	 * when every channel's is.  A channel outside it only ever meets the
	 * result in a selection that takes something else, so the code
	 * generator may run the message for the guard's channels alone and
	 * skip it when no channel is in the guard.  Other
	 * instructions leave it zero.
	 */
	uint32_t guard;

	/*
	 * A TEXTURE instruction: the shape of the image it reads
	 * (DRV_GPU_IR_IMAGE_*).  Other instructions leave it zero.
	 */
	uint32_t image_shape;

	/*
	 * A SAMPLE, SAMPLE_BIAS, SAMPLE_LOD or TEXTURE instruction: the element
	 * of the array of descriptors at set `location`, binding `immediate`
	 * it reads (the uniform of that set, binding and element); zero for a
	 * binding that is not an array.  Other instructions leave it zero: the
	 * uniform they name by its index is the element.
	 */
	uint32_t element;

	/*
	 * Nonzero when the instruction was lowered from a result decorated
	 * NoContraction (GLSL's precise): the code generator keeps it apart
	 * from the operations it reads and that read it, so no product and
	 * sum become one fused multiply-add with a different rounding.
	 */
	uint32_t no_contraction;
};

/*
 * A parsed shader ready for lowering by the selected GPU backend.
 *
 * The parser allocates it with its lists and drv_gpu_shader_ir_free()
 * releases it.  A caller that builds one by hand (the rectangle kernels)
 * owns its storage and never passes it to the free function.
 */
struct drv_gpu_shader_ir {
	enum drv_gpu_shader_stage stage;
	struct drv_gpu_shader_ir_io *inputs;
	uint32_t input_count;
	struct drv_gpu_shader_ir_io *outputs;
	uint32_t output_count;
	struct drv_gpu_shader_ir_uniform *uniforms;
	uint32_t uniform_count;
	struct drv_gpu_shader_ir_inst *instructions;
	uint32_t instruction_count;
	uint32_t value_count;

	/* Bytes of push constants the shader reads. */
	uint32_t push_bytes;

	/*
	 * Compute: the workgroup's size in invocations along x, y and z, from
	 * the LocalSize or LocalSizeId execution mode; zero for another stage.
	 */
	uint32_t local_size[3];

	/*
	 * Compute: the bytes of shared memory the workgroup's
	 * Workgroup variables take, and nonzero when the shader has a
	 * workgroup barrier.
	 */
	uint32_t shared_bytes;
	uint32_t uses_barrier;

	/*
	 * Geometry, from the execution modes: the vertices of one
	 * input primitive (1, 2, 4, 3 or 6), the primitive emitted
	 * (DRV_GPU_IR_OUTPUT_*) and the most vertices one invocation emits;
	 * zero for another stage.
	 */
	uint32_t vertices_in;
	uint32_t output_topology;
	uint32_t max_vertices;

	/*
	 * Geometry: the invocations for each input primitive, from the
	 * Invocations execution mode (1 when it is absent); zero for another
	 * stage.
	 */
	uint32_t invocations;

	/*
	 * Geometry: nonzero when the shader ends a strip
	 * (END_PRIMITIVE), reads gl_PrimitiveIDIn, or writes gl_Layer.
	 */
	uint32_t uses_end_primitive;
	uint32_t uses_primitive_id;
	uint32_t writes_layer;

	/*
	 * Any graphics stage: nonzero when the shader reads gl_ViewIndex, so
	 * a multiview draw needs one compilation of it for each view.
	 */
	uint32_t uses_view_index;

	/*
	 * Fragment: nonzero for the EarlyFragmentTests execution mode, which
	 * runs the depth and stencil tests before the shader, so a fragment
	 * they fail never runs it (its memory writes included).  Without it a
	 * shader that writes memory runs for every fragment the tests later
	 * reject too.
	 */
	uint32_t early_fragment_tests;

	/*
	 * Compute, a kernel given raw addresses: nonzero for the version of the
	 * argument layout of the device family, by which the backend places the
	 * push data and takes the workgroup's size when the kernel is
	 * dispatched (local_size is then not used).  Zero for a shader of the
	 * graphics API.
	 */
	uint32_t native_abi;

	/* The bytes of private memory each invocation takes; zero for none. */
	uint32_t private_bytes;
};

#endif /* DRIVERS_GPU_COMPILER_IR_H */
