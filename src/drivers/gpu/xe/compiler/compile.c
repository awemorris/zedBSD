/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Baseline shader code generator of the Xe2 backend: lowers the scalar IR
 * to Xe2 EU code one instruction at a time, no optimization.
 *
 * An IR value is 32 bits (a float, an integer or a Boolean) per channel,
 * which is exactly one 64-byte general register in a SIMD16 dispatch, so a
 * value lives in one register from its definition to its last use.  The IR
 * is SSA apart from the loop variables, so the last use is known from one
 * look over the instructions, widened for loops: a value made before a loop
 * and read inside it lives to the loop's end, since the loop reads it again
 * on every pass.  A Boolean is all ones or zero, as CMP writes it; it is
 * read as a signed integer.
 *
 * The shader is lowered for one instruction set target (struct xe_eu_target):
 * the register size, the channels of a thread and the cache controls come
 * from it.  The conventions below are written for Xe2; a stage is lowered
 * for Gen12.5 only once its bit is in COMPILE_GEN125_STAGES, and any other
 * stage is refused for it (ENOTSUP) rather than lowered as Xe2's.
 *
 * A shader whose values do not fit the registers at once is refused
 * (ENOTSUP); nothing is moved to scratch memory.  The compute stage
 * (compile-compute.inc), the vertex and the fragment stage
 * (compile-graphics.inc) and the geometry stage (compile-geometry.inc) are
 * lowered.
 *
 * Memory is reached through the load/store cache (LSC): a storage buffer or
 * a pulled uniform block by a flat 64-bit address per channel, shared memory
 * by a 32-bit offset per channel, the push data by a transposed block load
 * of one address.  The register and message conventions are in the table
 * below.  The encoded words are returned for the caller to place in a GPU
 * object.
 */

#include "compiler.h"
#include "eu.h"
#include <kern/kcrt.h>

#include <kern/kmem.h>

#include <uapi/errno.h>

#include "../../compiler/skip.h"
#include "eu-encoding.h"

/*
 * Register conventions of a SIMD16 dispatch on Xe2 (one register = one
 * 32-bit value to a channel, 64 bytes).
 *
 * Push data:     the push constants, then the uniform blocks' ranges and the
 *                storage buffers' and pulled blocks' addresses (16 bytes
 *                each: the address's low and high word, then the range), at
 *                the byte offsets xe_compile_blocks() gives, 64 bytes to a
 *                register, read as scalar regions.
 * Values:        right after the stage's payload, up to r126 (r127 is the
 *                payload of the message that ends the thread, which has to
 *                sit in r112..r127).  The temporaries of a multi-instruction
 *                lowering are taken from the same registers for the length of
 *                that one lowering.
 * Flags:         f0.0 is written by every comparison and read by the SEL of a
 *                SELECT, the WHILE that ends a loop, the IF of a region jumped
 *                over or the predicated message right after its own comparison.
 * Regions:       a region no channel of the thread wants (SKIP_BEGIN ..
 *                SKIP_END, where ../../compiler/skip.c proves it may be left
 *                out) is jumped over by an IF that either every running
 *                channel takes or none does.
 * Loops:         the body runs between the loop's first instruction and a
 *                WHILE predicated on the channels that go round again; a
 *                channel that stops waits after the WHILE until the others
 *                stop too, so it no longer writes a register.
 * A64 messages:  the 64-bit address of each channel in two registers, low
 *                and high word interleaved (channel n's at bytes 8 n .. 8 n + 7),
 *                one register of data or reply.
 * Compute:       compile-compute.inc.
 * Vertex, fragment: compile-graphics.inc.
 * Geometry:      compile-geometry.inc.
 */

/*
 * The cache control that leaves the choice to the surface's own setting.
 *
 * It is 0 on both targets (XE2_EU_LSC_CACHE_DEFAULT and
 * GEN125_EU_LSC_CACHE_DEFAULT), so it is not a field of the target; the
 * other cache controls are (struct xe_eu_target).
 */
#define COMPILE_LSC_CACHE_DEFAULT	XE2_EU_LSC_CACHE_DEFAULT

/* A message that ends the thread reads r112..r127 only; the last of them is its payload. */
#define COMPILE_EOT_GRF		112U
#define COMPILE_MAX_GRF		127U

/* The highest register a value may be given: the one below the thread's end. */
#define COMPILE_LAST_VALUE_GRF	(COMPILE_MAX_GRF - 1U)

/* The value_grf entry of a value that has no register yet. */
#define COMPILE_NO_GRF		0U

/* The def_index entry of a value no instruction defines. */
#define COMPILE_NO_INDEX	0xFFFFFFFFU

/* The deepest nesting of loops the code generator follows. */
#define COMPILE_MAX_LOOPS	16U

/* The most regions jumped over in the loops open at one time; the ones past it run for every thread. */
#define COMPILE_MAX_LOOP_SKIPS	64U

/*
 * The IR instructions a region needs for its IF: the IF costs six EU
 * instructions (clearing the flag, two comparisons, the flag's store, IF and
 * ENDIF), so a shorter region runs for every thread.
 */
#define COMPILE_SKIP_MIN_INSTRUCTIONS	6U

/*
 * What this compiler asks of the region check: a load at a wrong address
 * faults (a flat 64-bit address), a quad's pixels are kept whole, and the
 * lowering closes a region where the check says and makes its constants
 * first.
 */
#define COMPILE_SKIP_FLAGS	(DRV_GPU_IR_SKIP_CLEAN_LOADS | DRV_GPU_IR_SKIP_CLEAN_QUADS | DRV_GPU_IR_SKIP_SHORT_END | \
				 DRV_GPU_IR_SKIP_LOOP_MASKS | DRV_GPU_IR_SKIP_CONSTANTS_FIRST)

/*
 * The stages the code generator lowers for the Gen12.5 target: one bit for
 * each stage (1 << DRV_GPU_STAGE_...).  A stage whose bit is clear is
 * refused (ENOTSUP) before any lowering, so a Gen12.5 kernel is never made
 * from a lowering written for Xe2; Xe2 lowers every stage.
 */
#define COMPILE_GEN125_STAGES	((1U << DRV_GPU_STAGE_COMPUTE) | (1U << DRV_GPU_STAGE_VERTEX) | (1U << DRV_GPU_STAGE_FRAGMENT) | \
				 (1U << DRV_GPU_STAGE_GEOMETRY))

/*
 * Nonzero when the code generator lowers sampling and texture
 * instructions for the Gen12.5 target.  While it is zero a shader that
 * samples is refused (ENOTSUP) even in a stage that is open, because the
 * sampler messages are Xe2's.  The sampler messages of Gen12.5 are the same
 * messages in the same parameter order, with the SIMD8 form of the mode.
 */
#define COMPILE_GEN125_SAMPLER	1U

/*
 * The bytes a storage buffer's or a pulled uniform block's address takes in
 * the push data: the low and the high word of the address, the range, and
 * one word of padding; and the byte of the range.
 */
#define COMPILE_ADDRESS_BYTES		16U
#define COMPILE_ADDRESS_RANGE_BYTE	8U

/* A pushed uniform block's range is widened to whole units of this many bytes. */
#define COMPILE_BLOCK_UNIT_BYTES	32U

/* The push constants end on a multiple of this many bytes, where the blocks start. */
#define COMPILE_PUSH_CONSTANT_ALIGN	16U

/*
 * The float 4294966784.0 (2^32 - 512) as bits: a reciprocal times it,
 * converted to an integer, is the first estimate of 2^32 / divisor.
 *
 * Procedure referenced: Mesa 25.0.7 src/compiler/nir/nir_lower_idiv.c
 * (emit_udiv).
 */
#define COMPILE_RECIPROCAL_SCALE	0x4F7FFFFEU

/* The registers an unsigned division takes while it runs (xe_compile_divide_unsigned()). */
#define COMPILE_DIVIDE_TEMPORARIES	8U

/* The places a fragment thread's payload puts what the kernel reads, for one target (compile-graphics.inc). */
struct xe_compile_fs_layout;

/*
 * One loop of the IR: the index of its LOOP_BEGIN and of its LOOP_END.
 *
 * The liveness pass lists them in the order their ends come, so an inner
 * loop is always before the loop around it.
 */
struct xe_compile_loop {
	uint32_t begin;
	uint32_t end;
};

/*
 * The lowering state threaded through the instruction walk.
 *
 * It lives on the stack of xe_compile_run() for one compile and owns
 * the encoder buffer and the value maps until the compile ends.
 */
struct xe_compile_state {
	const struct drv_gpu_shader_ir *ir;

	/* The instruction set target the shader is lowered for: its register size, channels and cache controls. */
	const struct xe_eu_target *target;
	struct xe_eu_buf code;

	/* Geometry: the binary of the vertex shader whose VUE the inputs are read from; NULL for none. */
	const struct xe_shader_binary *producer;

	/* The register a value lives in; COMPILE_NO_GRF before its definition. */
	uint32_t *value_grf;

	/* The index of the last instruction reading a value, widened for loops. */
	uint32_t *last_use;

	/* The index of the instruction that first defines a value; COMPILE_NO_INDEX for none. */
	uint32_t *def_index;

	/* Nonzero once no register was found for a value or a temporary: the shader is refused. */
	int out_of_registers;

	uint8_t grf_busy[COMPILE_MAX_GRF + 1U];

	/* The instruction being lowered. */
	uint32_t index;

	/* One past the highest register ever used. */
	uint32_t grf_high;

	/* The registers values are given. */
	uint32_t first_value_grf;
	uint32_t last_value_grf;

	int error;

	/* The IR asks for something this compiler cannot lower. */
	int unsupported;

	/* The first register of the push data, and how many registers it takes. */
	uint32_t push_grf;
	uint32_t push_regs;

	/* The bytes of push data the push constants take, before the blocks. */
	uint32_t push_constant_bytes;

	/* Per block: the uniform of the IR, where it starts in the push data, and the first byte pushed and how many. */
	uint32_t block_uniform[XE_SHADER_MAX_BLOCKS];
	uint32_t block_push_offset[XE_SHADER_MAX_BLOCKS];
	uint32_t block_first_byte[XE_SHADER_MAX_BLOCKS];
	uint32_t block_bytes[XE_SHADER_MAX_BLOCKS];
	uint32_t block_count;

	/* Nonzero for a block that is a storage buffer's address (see struct xe_shader_block). */
	uint8_t block_address[XE_SHADER_MAX_BLOCKS];

	/* Nonzero for a uniform block read from memory at its address: it did not fit the push data. */
	uint8_t block_pulled[XE_SHADER_MAX_BLOCKS];

	/* The instruction position of each loop being lowered, innermost last. */
	uint32_t loop_tops[COMPILE_MAX_LOOPS];
	uint32_t loop_depth;

	/*
	 * Per IR instruction: what drv_gpu_ir_skip_regions() says of it -- where
	 * the region of a SKIP_BEGIN a thread may jump over ends, and the
	 * constants in it to make before the jump.
	 */
	uint32_t *skip_ok;

	/* While a region with an IF is lowered: nonzero, the IF's position, and the instruction its ENDIF comes before. */
	int skip_active;
	uint32_t skip_if;
	uint32_t skip_end;

	/*
	 * The ENDIFs inside loops whose WHILE is not placed yet: the position of
	 * each and the loop depth it is at.  The WHILE of that depth points
	 * their JIP at itself, and they leave the list; an ENDIF outside every
	 * loop keeps the next instruction.
	 */
	uint32_t endif_position[COMPILE_MAX_LOOP_SKIPS];
	uint32_t endif_depth[COMPILE_MAX_LOOP_SKIPS];
	uint32_t endif_count;

	/*
	 * The condition value plus one whose "not zero" f0.0 holds for the
	 * SELECT just lowered, zero for none: a SELECT right after one on the
	 * same condition reuses the flag.
	 */
	uint32_t select_flag;

	/*
	 * Compute: the first register of the thread's own data (the local
	 * IDs), and how many registers it takes -- none when the kernel reads
	 * no local ID.
	 */
	uint32_t per_thread_grf;
	uint32_t per_thread_regs;

	/*
	 * Vertex and fragment: the input locations read and the varying
	 * locations written, ascending, and the first register of the
	 * attributes (vertex) or of the inputs' setup data (fragment).
	 */
	uint32_t inputs[XE_SHADER_MAX_INPUTS];
	uint32_t input_count;
	uint32_t varyings[XE_SHADER_MAX_INPUTS];
	uint32_t varying_count;
	uint32_t input_grf;

	/*
	 * Vertex: the first register of the staged VUE; or, for a shader whose
	 * staged VUE would leave too few registers to its values, nonzero
	 * direct_vue: each store goes to the URB as it runs.
	 */
	uint32_t vue_grf;
	uint8_t direct_vue;

	/*
	 * Fragment: the colour locations stored (bit n for location n), and
	 * what else the kernel stores, reads or does (see struct
	 * xe_shader_binary).
	 */
	uint32_t fs_outputs;
	uint8_t uses_kill;
	uint8_t uses_second_color;
	uint8_t writes_depth;
	uint8_t writes_sample_mask;
	uint8_t writes_point_size;
	uint8_t uses_linear;
	uint8_t uses_depth;
	uint8_t uses_w;
	uint8_t uses_coverage_mask;

	/* Fragment: where the target's payload and render-target write put what the kernel reads and says (compile-graphics.inc). */
	const struct xe_compile_fs_layout *fs;

	/* Fragment: the payload registers of what the kernel reads beyond the perspective barycentrics. */
	uint32_t fs_linear_grf;
	uint32_t fs_depth_grf;
	uint32_t fs_w_grf;
	uint32_t fs_coverage_grf;

	/*
	 * Geometry: the register of the first input vertex's handle; the
	 * registers of the number of vertices emitted, the output handle
	 * without the instance bits and the byte address of the next vertex;
	 * the register that gathers the cut bits and how many bits the control
	 * data header holds (0 when the shader ends no strip); and the layout
	 * of the output entry (see struct xe_shader_binary).
	 */
	uint32_t gs_handle_grf;
	uint32_t gs_count_grf;
	uint32_t gs_out_grf;
	uint32_t gs_vertex_grf;
	uint32_t gs_cut_grf;
	uint32_t gs_control_bits;
	uint32_t gs_vertex_hwords;
	uint32_t gs_control_hwords;
	uint32_t gs_urb_entry_size;
};

static void xe_compile_reset(struct xe_compile_state *state);
static int xe_compile_attempt(struct xe_compile_state *state);
static uint32_t xe_compile_operands(const struct drv_gpu_shader_ir_inst *inst);
static uint32_t xe_compile_source(const struct drv_gpu_shader_ir_inst *inst, uint32_t index);
static uint32_t xe_compile_results(const struct drv_gpu_shader_ir_inst *inst);
static int xe_compile_liveness(struct xe_compile_state *state);
static void xe_compile_widen_loops(struct xe_compile_state *state, const struct xe_compile_loop *loops, uint32_t loop_count);
static uint32_t xe_compile_grf(struct xe_compile_state *state, uint32_t value);
static struct xe_eu_reg xe_compile_push_word(const struct xe_compile_state *state, uint32_t byte);
static uint32_t xe_compile_define(struct xe_compile_state *state, uint32_t value);
static uint32_t xe_compile_temporaries(struct xe_compile_state *state, uint32_t count);
static void xe_compile_free(struct xe_compile_state *state, uint32_t grf, uint32_t count);
static void xe_compile_release(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_instruction(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_predicate(struct xe_compile_state *state, uint32_t predicate_grf);
static uint32_t xe_compile_lsc(struct xe_compile_state *state, uint32_t opcode, uint32_t addr_size, uint32_t cache, uint32_t payload, uint32_t reply);
static int xe_compile_address_block(struct xe_compile_state *state, uint32_t uniform, uint32_t *block);
static void xe_compile_address(struct xe_compile_state *state, uint32_t block, struct xe_eu_reg offset, uint32_t payload);
static void xe_compile_load_push(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_load_block(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_load_pulled(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst, uint32_t block);
static int xe_compile_block_indirect(const struct xe_compile_state *state, uint32_t uniform);
static void xe_compile_storage(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_arithmetic(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_negate(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_math(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_unary(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_minmax(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_compare(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_logic(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_select(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_integer(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_multiply(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_multiply_low(struct xe_compile_state *state, uint32_t dst, uint32_t left, uint32_t right, uint32_t high);
static void xe_compile_multiply_high(struct xe_compile_state *state, uint32_t dst, uint32_t left, uint32_t right, uint32_t scratch);
static void xe_compile_divide(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_divide_unsigned(struct xe_compile_state *state, uint32_t dst, uint32_t dividend, uint32_t divisor, int remainder, uint32_t scratch);
static void xe_compile_convert(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_integer_compare(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_move(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_half(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_loop_begin(struct xe_compile_state *state);
static void xe_compile_loop_end(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static uint32_t xe_compile_if_any(struct xe_compile_state *state, uint32_t predicate);
static void xe_compile_skip_begin(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_skip_close(struct xe_compile_state *state);
static void xe_compile_interface(struct xe_compile_state *state);
static void xe_compile_blocks(struct xe_compile_state *state);
static void xe_compile_prologue(struct xe_compile_state *state);
static void xe_compile_terminate(struct xe_compile_state *state);
static void xe_compile_describe(const struct xe_compile_state *state, struct xe_shader_binary *binary);
static void xe_compile_describe_samplers(const struct xe_compile_state *state, struct xe_shader_binary *binary);
static void xe_compile_compute_interface(struct xe_compile_state *state);
static void xe_compile_compute_prologue(struct xe_compile_state *state);
static void xe_compile_load_system(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_storage_size(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_atomic(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static int xe_compile_atomic_opcode(struct xe_compile_state *state, uint32_t operation, uint32_t *opcode);
static void xe_compile_shared(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_atomic_shared(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_fence(struct xe_compile_state *state, uint32_t fences);
static void xe_compile_barrier(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static uint32_t xe_compile_group_threads(const struct xe_compile_state *state);
static void xe_compile_terminate_compute(struct xe_compile_state *state);
static void xe_compile_describe_compute(const struct xe_compile_state *state, struct xe_shader_binary *binary);
static void xe_compile_graphics_interface(struct xe_compile_state *state);
static void xe_compile_note(struct xe_compile_state *state, uint32_t *list, uint32_t *count, uint32_t location);
static int xe_compile_rank(const uint32_t *list, uint32_t count, uint32_t location, uint32_t *rank);
static int xe_compile_input_flat(const struct xe_compile_state *state, uint32_t location);
static int xe_compile_input_linear(const struct xe_compile_state *state, uint32_t location);
static uint32_t xe_compile_fs_outputs(const struct xe_compile_state *state);
static const struct xe_compile_fs_layout *xe_compile_fs_layout_of(const struct xe_eu_target *target);
static struct xe_eu_reg xe_compile_row(const struct xe_compile_state *state, uint32_t nr, uint32_t type);
static struct xe_eu_reg xe_compile_low_words(const struct xe_compile_state *state, uint32_t nr);
static void xe_compile_graphics_prologue(struct xe_compile_state *state);
static void xe_compile_vue_written(const struct xe_compile_state *state, uint8_t written[COMPILE_MAX_GRF + 1U]);
static void xe_compile_load_input(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_frag_coord(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_store_output(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_kill(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static int xe_compile_sampler_index(const struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst, uint32_t *sampler);
static void xe_compile_sample(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_texture(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_level_layer(struct xe_compile_state *state, uint32_t dst, uint32_t level_grf, uint32_t layer_grf, uint32_t scratch);
static void xe_compile_multisample_fetch(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst, uint32_t sampler);
static uint32_t xe_compile_reply(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_sampler_send(struct xe_compile_state *state, uint32_t dst, uint32_t payload, uint32_t length, uint32_t header, uint32_t message, uint32_t sampler, int half);
static void xe_compile_sampler_header(struct xe_compile_state *state, uint32_t header_grf, uint32_t bits);
static void xe_compile_derivative(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_terminate_vertex(struct xe_compile_state *state);
static void xe_compile_urb_write(struct xe_compile_state *state, uint32_t slot, uint32_t count, uint32_t mask, uint32_t data, uint32_t address, int end_of_thread);
static void xe_compile_urb_write_simd8(struct xe_compile_state *state, uint32_t slot, uint32_t count, uint32_t mask, uint32_t data, uint32_t address, int end_of_thread);
static void xe_compile_direct_vue_prologue(struct xe_compile_state *state);
static void xe_compile_terminate_fragment(struct xe_compile_state *state);
static void xe_compile_rt_write(struct xe_compile_state *state, uint32_t location, uint32_t payload, uint32_t second, uint32_t length, uint32_t extended, int last);
static void xe_compile_describe_graphics(const struct xe_compile_state *state, struct xe_shader_binary *binary);
static void xe_compile_geometry_interface(struct xe_compile_state *state);
static void xe_compile_geometry_prologue(struct xe_compile_state *state);
static uint32_t xe_compile_geometry_urb(struct xe_compile_state *state, uint32_t opcode, uint32_t vector);
static uint32_t xe_compile_geometry_simd8_write(uint32_t global, uint32_t header_regs, int per_slot, int channel_mask);
static uint32_t xe_compile_geometry_simd8_read(uint32_t slot, uint32_t length);
static void xe_compile_control_write_simd8(struct xe_compile_state *state, int predicated);
static struct xe_eu_reg xe_compile_geometry_handle(const struct xe_compile_state *state, uint32_t vertex, int instanced);
static void xe_compile_flush_cut_bits(struct xe_compile_state *state, uint32_t live_grf);
static void xe_compile_control_write(struct xe_compile_state *state, int predicated);
static void xe_compile_load_vertex_input(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_geometry_store_output(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_emit_vertex(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_end_primitive(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_geometry_system(struct xe_compile_state *state, const struct drv_gpu_shader_ir_inst *inst);
static void xe_compile_terminate_geometry(struct xe_compile_state *state);
static void xe_compile_describe_geometry(const struct xe_compile_state *state, struct xe_shader_binary *binary);
static int xe_compile_run(const struct xe_eu_target *target, const struct drv_gpu_shader_ir *ir, const struct xe_shader_binary *producer, struct xe_shader_binary **out);
static int xe_compile_known_target(const struct xe_eu_target *target);
static int xe_compile_stage_lowered(const struct xe_eu_target *target, enum drv_gpu_shader_stage stage);
static int xe_compile_sampler_lowered(const struct xe_eu_target *target);
static uint32_t xe_compile_barrier_active(const struct xe_eu_target *target);
static uint32_t xe_compile_per_thread_shift(const struct xe_compile_state *state);

/*
 * Compiles one shader IR into an Xe2 EU binary.
 *
 * Returns 0 and the binary in `*out`, ENOTSUP for IR this compiler cannot
 * lower (never approximated) -- a stage it has no lowering for, or values
 * that do not fit the registers at once among them -- EINVAL for
 * inconsistent IR or an encoder failure, or ENOMEM.  On a failure `*out` is
 * NULL.
 */
int
drv_xe_shader_compile(
	const struct drv_gpu_shader_ir *ir,
	struct xe_shader_binary **out)
{
	int error;

	/* Compiles the stage on its own, for Xe2. */
	error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir, NULL, out);
	if (error != 0)
		return error;

	/* Succeeded: the binary is in `*out`. */
	return 0;
}

/*
 * Compiles one shader IR of a graphics pipeline against the stage before it.
 *
 * A geometry shader reads its per-vertex inputs from the VUE of the vertex
 * shader `producer`; a fragment shader's inputs are placed by the draw's
 * setup, so its kernel does not depend on `producer`, whose stage is only
 * checked.
 */
int
drv_xe_shader_compile_stage(
	const struct drv_gpu_shader_ir *ir,
	const struct xe_shader_binary *producer,
	struct xe_shader_binary **out)
{
	int error;

	/* Compiles the stage against its producer, for Xe2. */
	error = drv_xe_shader_compile_for(&xe_eu_target_xe2, ir, producer, out);
	if (error != 0)
		return error;

	/* Succeeded: the binary is in `*out`. */
	return 0;
}

/*
 * Returns the instruction set target of a graphics IP version (see
 * compiler.h), NULL for a version without one.
 *
 * This is the one place a graphics version number is compared; the code
 * generator reads the target's fields after it.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pci.c
 * (graphics_ips[]: the graphics IP versions 12.70, 12.71, 12.74 and 20.04,
 * written here as version_x100 the way platform.c carries them); Mesa
 * 25.0.7 src/intel/dev/intel_device_info.c (MTL_FEATURES, which the Arrow
 * Lake products share, verx10 125; XE2_FEATURES, verx10 200: the
 * instruction set of each family).
 */
const struct xe_eu_target *
drv_xe_shader_target(
	unsigned graphics_version_x100)
{
	/* Names the target of the version, if the compiler has one. */
	switch (graphics_version_x100) {
	case 2004U:
		/* Xe2_LPG (Lunar Lake). */
		return &xe_eu_target_xe2;

	case 1270U:
	case 1271U:
	case 1274U:
		/* Xe_LPG and Xe_LPG+ (Meteor Lake, Arrow Lake). */
		return &xe_eu_target_gen125;

	default:
		break;
	}

	/* A version this compiler has no target for. */
	return NULL;
}

/*
 * Compiles one shader IR for `target` against the stage before it (see
 * compiler.h).
 */
int
drv_xe_shader_compile_for(
	const struct xe_eu_target *target,
	const struct drv_gpu_shader_ir *ir,
	const struct xe_shader_binary *producer,
	struct xe_shader_binary **out)
{
	int known;
	int lowered;
	int error;

	/* The caller receives nothing unless the whole shader lowers. */
	*out = NULL;

	/* Only the two targets this compiler defines are accepted, by address: a copy with the same contents is not one of them. */
	known = xe_compile_known_target(target);
	if (known == 0)
		return EINVAL;

	/* A stage past the known ones is inconsistent IR. */
	if (ir->stage >= DRV_GPU_STAGE_COUNT)
		return EINVAL;

	/* Only a geometry shader or a fragment shader has a stage before it, and a producer's own VUE must be one a binary describes. */
	if (producer != NULL) {
		if (ir->stage == DRV_GPU_STAGE_GEOMETRY) {
			if (producer->stage != DRV_GPU_STAGE_VERTEX)
				return EINVAL;
		} else if (ir->stage == DRV_GPU_STAGE_FRAGMENT) {
			if (producer->stage != DRV_GPU_STAGE_VERTEX && producer->stage != DRV_GPU_STAGE_GEOMETRY)
				return EINVAL;
		} else {
			return EINVAL;
		}
		if (producer->varying_count > XE_SHADER_MAX_INPUTS)
			return EINVAL;

		/* A producer compiled for another target has registers of another size and another channel count. */
		if (producer->grf_bytes != target->grf_bytes)
			return EINVAL;
		if (producer->simd != target->simd)
			return EINVAL;
	}

	/* A target whose encoder is not there cannot make a kernel. */
	if (target->format == NULL)
		return ENOTSUP;

	/* A stage the target has no lowering for yet is refused, not lowered as another target's. */
	lowered = xe_compile_stage_lowered(target, ir->stage);
	if (lowered == 0)
		return ENOTSUP;

	/* Lowers the shader. */
	error = xe_compile_run(target, ir, producer, out);
	if (error != 0)
		return error;

	/* Succeeded: the binary is in `*out`. */
	return 0;
}

/*
 * Lowers one shader IR into an EU binary for `target`; `producer` is the
 * binary of the stage before a geometry shader, or NULL.  The arguments are
 * those drv_xe_shader_compile_for() has checked; the results are its.
 */
static int
xe_compile_run(
	const struct xe_eu_target *target,
	const struct drv_gpu_shader_ir *ir,
	const struct xe_shader_binary *producer,
	struct xe_shader_binary **out)
{
	struct xe_compile_state state;
	struct xe_shader_binary *binary;
	const uint32_t *words;
	size_t map_entries;
	size_t code_size;
	size_t bytes;
	int error;

	/* The caller receives nothing unless the whole shader lowers. */
	*out = NULL;

	/* Allocates the binary and records what is known before lowering. */
	binary = kern_calloc(1U, sizeof(*binary));
	if (binary == NULL)
		return ENOMEM;
	binary->stage = ir->stage;
	binary->grf_bytes = target->grf_bytes;
	binary->simd = target->simd;

	/* Prepares the state: the IR, the target and an empty encoder buffer. */
	kern_memset(&state, 0, sizeof(state));
	state.ir = ir;
	state.target = target;
	state.producer = producer;
	drv_xe_eu_init(&state.code, target);

	/* The register, last-use and definition maps and the skippable regions share one allocation, which starts every value without a register. */
	map_entries = 3U * (size_t)ir->value_count + (size_t)ir->instruction_count;
	if (map_entries == 0U)
		map_entries = 3U;
	state.value_grf = kern_calloc(map_entries, sizeof(uint32_t));
	if (state.value_grf == NULL) {
		drv_xe_eu_free(&state.code);
		kern_free(binary);
		return ENOMEM;
	}

	/* Places the liveness lists after the value-register table. */
	state.last_use = state.value_grf + ir->value_count;
	state.def_index = state.last_use + ir->value_count;
	state.skip_ok = state.def_index + ir->value_count;

	/* Decides which regions a thread may jump over. */
	drv_gpu_ir_skip_regions(ir, COMPILE_SKIP_FLAGS, state.skip_ok);

	/* Lowers the whole shader. */
	error = xe_compile_attempt(&state);

	/* The jumps take registers of their own: a shader that ran out is lowered again without them. */
	if (error == 0 && state.out_of_registers != 0) {
		xe_compile_reset(&state);
		error = xe_compile_attempt(&state);
	}
	if (error != 0) {
		drv_xe_eu_free(&state.code);
		kern_free(state.value_grf);
		kern_free(binary);
		return error;
	}

	/* A shader that needs something this compiler cannot lower, or more registers than there are, is refused. */
	if (state.unsupported != 0 || state.out_of_registers != 0) {
		drv_xe_eu_free(&state.code);
		kern_free(state.value_grf);
		kern_free(binary);
		return ENOTSUP;
	}

	/* An encoder or allocator failure abandons the whole shader. */
	if (state.error != 0 || state.code.error != 0) {
		drv_xe_eu_free(&state.code);
		kern_free(state.value_grf);
		kern_free(binary);
		return EINVAL;
	}

	/* Reads the encoded words; an empty kernel still gets one byte of storage. */
	words = drv_xe_eu_data(&state.code, &bytes);
	if (bytes == 0U) {
		code_size = 1U;
	} else {
		code_size = bytes;
	}

	/* The encoded words are copied into the binary the caller owns. */
	binary->code = kern_calloc(code_size, 1U);
	if (binary->code == NULL) {
		drv_xe_eu_free(&state.code);
		kern_free(state.value_grf);
		kern_free(binary);
		return ENOMEM;
	}

	/* Copies the instruction stream into the binary. */
	kern_memcpy(binary->code, words, bytes);
	binary->code_bytes = (uint32_t)bytes;

	/* Records what a dispatch has to program around the kernel. */
	xe_compile_describe(&state, binary);

	/* The encoder buffer and the value maps are only needed while lowering. */
	drv_xe_eu_free(&state.code);
	kern_free(state.value_grf);

	/* Succeeded: the caller can place and run this shader. */
	*out = binary;
	return 0;
}

/*
 * Clears the lowering state for another attempt with no region jumped over,
 * keeping the IR, the target, the producer and the maps.
 */
static void
xe_compile_reset(
	struct xe_compile_state *state)
{
	const struct drv_gpu_shader_ir *ir;
	const struct xe_eu_target *target;
	const struct xe_shader_binary *producer;
	uint32_t *value_grf;
	uint32_t *skip_ok;
	uint32_t index;

	/* Remembers what lasts. */
	ir = state->ir;
	target = state->target;
	producer = state->producer;
	value_grf = state->value_grf;
	skip_ok = state->skip_ok;

	/* Drops the first attempt's code and clears everything else. */
	drv_xe_eu_free(&state->code);
	kern_memset(state, 0, sizeof(*state));
	drv_xe_eu_init(&state->code, target);

	/* Puts back what lasts. */
	state->ir = ir;
	state->target = target;
	state->producer = producer;
	state->value_grf = value_grf;
	state->last_use = value_grf + ir->value_count;
	state->def_index = state->last_use + ir->value_count;
	state->skip_ok = skip_ok;

	/* Every region runs for every thread. */
	for (index = 0U; index < ir->instruction_count; index++)
		state->skip_ok[index] = 0U;
}

/*
 * Releases a compiled shader binary and its EU code.
 */
void
drv_xe_shader_binary_free(
	struct xe_shader_binary *binary)
{
	/* Nothing was compiled. */
	if (binary == NULL)
		return;

	/* Releases the code, then the binary. */
	if (binary->code != NULL)
		kern_free(binary->code);
	kern_free(binary);
}

/*
 * Reports whether `target` is one of the targets this compiler defines.
 *
 * It compares addresses, so a copy of a target is not a target.
 */
static int
xe_compile_known_target(
	const struct xe_eu_target *target)
{
	/* The Xe2 target. */
	if (target == &xe_eu_target_xe2)
		return 1;

	/* The Gen12.5 target. */
	if (target == &xe_eu_target_gen125)
		return 1;

	/* Anything else, NULL included, is not a target. */
	return 0;
}

/*
 * Reports whether the code generator lowers `stage` for `target`.
 *
 * Xe2 lowers every stage; Gen12.5 only the stages whose bit is set in
 * COMPILE_GEN125_STAGES.
 */
static int
xe_compile_stage_lowered(
	const struct xe_eu_target *target,
	enum drv_gpu_shader_stage stage)
{
	uint32_t bit;

	/* Xe2 has a lowering for every stage. */
	if (target == &xe_eu_target_xe2)
		return 1;

	/* Gen12.5: the stage's bit in the set of stages opened so far. */
	bit = 1U << (uint32_t)stage;
	if ((COMPILE_GEN125_STAGES & bit) != 0U)
		return 1;

	/* This stage has no Gen12.5 lowering yet. */
	return 0;
}

/*
 * Reports whether the code generator lowers sampling and texture
 * instructions for `target`.
 */
static int
xe_compile_sampler_lowered(
	const struct xe_eu_target *target)
{
	/* Xe2 lowers every sampler instruction. */
	if (target == &xe_eu_target_xe2)
		return 1;

	/* Gen12.5: only once its own sampler messages are written. */
	if (COMPILE_GEN125_SAMPLER != 0U)
		return 1;

	/* No Gen12.5 sampler messages yet. */
	return 0;
}

/*
 * Returns the bit of the gateway barrier message's dword 2 that makes the
 * barrier wait only for the threads of the group still running, or 0 for a
 * target whose message does not have it: Xe2 has it (bit 8), Gen12.5 does
 * not.
 *
 * Values referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (setup_barrier_message_payload_gfx125: the active threads barrier is for
 * version 20 and later).
 */
static uint32_t
xe_compile_barrier_active(
	const struct xe_eu_target *target)
{
	/* Xe2: the active threads barrier. */
	if (target == &xe_eu_target_xe2)
		return 0x100U;

	/* Gen12.5: the barrier waits for every thread of the group. */
	return 0U;
}

/*
 * Lowers the whole shader into the empty encoder buffer.
 *
 * Returns 0 with the outcome in the state -- out_of_registers, unsupported
 * or error -- or the liveness pass's EINVAL, ENOTSUP or ENOMEM.  An attempt
 * that runs out of registers stops at the instruction that found none.
 */
static int
xe_compile_attempt(
	struct xe_compile_state *state)
{
	const struct drv_gpu_shader_ir *ir;
	uint32_t index;
	uint32_t value;
	int error;

	/* No value has a register or a reader yet. */
	ir = state->ir;
	for (value = 0U; value < ir->value_count; value++) {
		state->value_grf[value] = COMPILE_NO_GRF;
		state->last_use[value] = 0U;
	}

	/* Finds where each value is made and last read, the loops taken into account. */
	error = xe_compile_liveness(state);
	if (error != 0)
		return error;

	/* What the shader reads and writes fixes its payload. */
	xe_compile_interface(state);
	if (state->unsupported != 0 || state->out_of_registers != 0 || state->error != 0)
		return 0;
	xe_compile_prologue(state);

	/* Each IR instruction lowers to a short EU sequence in order. */
	for (index = 0U; index < ir->instruction_count; index++) {
		state->index = index;

		/* Closes the IF of a region that ends before this instruction. */
		if (state->skip_active != 0 && index == state->skip_end)
			xe_compile_skip_close(state);

		/* A constant the region's start made is done. */
		if (state->skip_active != 0 && state->skip_ok[index] != 0U)
			continue;

		/* Only a SELECT's own compare writes f0.0 between two SELECTs; anything else may write it. */
		if (ir->instructions[index].op != DRV_GPU_IR_SELECT)
			state->select_flag = 0U;
		xe_compile_instruction(state, &ir->instructions[index]);
		xe_compile_release(state, &ir->instructions[index]);

		/* An attempt that ran out of registers ends here. */
		if (state->out_of_registers != 0)
			return 0;
	}

	/* A loop left open has no WHILE to end it. */
	if (state->loop_depth != 0U)
		state->error = 1;

	/* The shader ends by retiring the thread. */
	xe_compile_terminate(state);

	/* Succeeded: the outcome of the attempt is in the state. */
	return 0;
}

/* Returns how many of an instruction's src[] name values. */
static uint32_t
xe_compile_operands(
	const struct drv_gpu_shader_ir_inst *inst)
{
	/* The operation decides how many sources it reads. */
	switch (inst->op) {
	case DRV_GPU_IR_STORE_OUTPUT:
	case DRV_GPU_IR_FNEG:
	case DRV_GPU_IR_RSQ:
	case DRV_GPU_IR_SIN:
	case DRV_GPU_IR_COS:
	case DRV_GPU_IR_RCP:
	case DRV_GPU_IR_SQRT:
	case DRV_GPU_IR_EXP2:
	case DRV_GPU_IR_LOG2:
	case DRV_GPU_IR_FABS:
	case DRV_GPU_IR_FLOOR:
	case DRV_GPU_IR_FRACT:
	case DRV_GPU_IR_NOT:
	case DRV_GPU_IR_KILL:
	case DRV_GPU_IR_FTRUNC:
	case DRV_GPU_IR_FROUND_EVEN:
	case DRV_GPU_IR_INEG:
	case DRV_GPU_IR_INOT:
	case DRV_GPU_IR_I2F:
	case DRV_GPU_IR_U2F:
	case DRV_GPU_IR_F2I:
	case DRV_GPU_IR_F2U:
	case DRV_GPU_IR_MOVE:
	case DRV_GPU_IR_LOOP_END:
	case DRV_GPU_IR_DDX:
	case DRV_GPU_IR_DDX_FINE:
	case DRV_GPU_IR_DDY:
	case DRV_GPU_IR_DDY_FINE:
	case DRV_GPU_IR_UNPACK_HALF:
	case DRV_GPU_IR_SKIP_BEGIN:
	case DRV_GPU_IR_LOAD_UBO_INDIRECT:
		return 1U;

	case DRV_GPU_IR_LOAD_STORAGE:
	case DRV_GPU_IR_LOAD_SHARED:
		/* The offset, and the predicate of a predicated load. */
		return 1U + inst->component;

	case DRV_GPU_IR_ATOMIC:
		/* The offset and the value, the comparator of a compare and exchange, then a predicate. */
		if (inst->immediate == DRV_GPU_IR_ATOMIC_CMPXCHG)
			return 3U + inst->component;
		return 2U + inst->component;

	case DRV_GPU_IR_FADD:
	case DRV_GPU_IR_FSUB:
	case DRV_GPU_IR_FMUL:
	case DRV_GPU_IR_SAMPLE:
	case DRV_GPU_IR_FMIN:
	case DRV_GPU_IR_FMAX:
	case DRV_GPU_IR_FLT:
	case DRV_GPU_IR_FGE:
	case DRV_GPU_IR_FEQ:
	case DRV_GPU_IR_FNEU:
	case DRV_GPU_IR_AND:
	case DRV_GPU_IR_OR:
	case DRV_GPU_IR_IADD:
	case DRV_GPU_IR_ISUB:
	case DRV_GPU_IR_IMUL:
	case DRV_GPU_IR_UDIV:
	case DRV_GPU_IR_UMOD:
	case DRV_GPU_IR_IDIV:
	case DRV_GPU_IR_IREM:
	case DRV_GPU_IR_IAND:
	case DRV_GPU_IR_IOR:
	case DRV_GPU_IR_IXOR:
	case DRV_GPU_IR_SHL:
	case DRV_GPU_IR_SHR:
	case DRV_GPU_IR_ASR:
	case DRV_GPU_IR_ILT:
	case DRV_GPU_IR_IGE:
	case DRV_GPU_IR_ULT:
	case DRV_GPU_IR_UGE:
	case DRV_GPU_IR_IEQ:
	case DRV_GPU_IR_INE:
	case DRV_GPU_IR_PACK_HALF:
		return 2U;

	case DRV_GPU_IR_SELECT:
	case DRV_GPU_IR_SAMPLE_BIAS:
	case DRV_GPU_IR_SAMPLE_LOD:
		return 3U;
	case DRV_GPU_IR_TEXTURE:
		/* A texture message reads its run of parameters. */
		return inst->src[1];

	case DRV_GPU_IR_STORE_STORAGE:
	case DRV_GPU_IR_STORE_SHARED:
		/* The offset and the word, and the predicate of a predicated store. */
		return 2U + inst->component;

	case DRV_GPU_IR_EMIT_VERTEX:
	case DRV_GPU_IR_END_PRIMITIVE:
		/* The predicate of the block the emit or the end is in. */
		return inst->component;

	case DRV_GPU_IR_LOAD_VERTEX_INPUT:
		/* The number of the vertex, when it is chosen at run time. */
		if (inst->immediate == DRV_GPU_IR_VERTEX_DYNAMIC)
			return 1U;
		return 0U;

	default:
		break;
	}

	/* Constants, loads, loop starts and the operations no stage here lowers read no value. */
	return 0U;
}

/*
 * Returns the value an instruction reads as its index-th source: src[index],
 * or for a texture message the index-th value of its run.
 */
static uint32_t
xe_compile_source(
	const struct drv_gpu_shader_ir_inst *inst,
	uint32_t index)
{
	/* A texture message's parameters are consecutive values from src[0]. */
	if (inst->op == DRV_GPU_IR_TEXTURE)
		return inst->src[0] + index;

	/* Succeeded: any other instruction names each source. */
	return inst->src[index];
}

/* Returns how many consecutive values an instruction defines from its dst. */
static uint32_t
xe_compile_results(
	const struct drv_gpu_shader_ir_inst *inst)
{
	/* A sample defines four; a store, a fence, a loop mark or a no-op none; anything else one. */
	switch (inst->op) {
	case DRV_GPU_IR_SAMPLE:
	case DRV_GPU_IR_SAMPLE_BIAS:
	case DRV_GPU_IR_SAMPLE_LOD:
	case DRV_GPU_IR_TEXTURE:
	case DRV_GPU_IR_IMAGE_READ:
		return 4U;

	case DRV_GPU_IR_STORE_OUTPUT:
	case DRV_GPU_IR_STORE_STORAGE:
	case DRV_GPU_IR_STORE_SHARED:
	case DRV_GPU_IR_IMAGE_WRITE:
	case DRV_GPU_IR_BARRIER:
	case DRV_GPU_IR_FENCE:
	case DRV_GPU_IR_KILL:
	case DRV_GPU_IR_NOP:
	case DRV_GPU_IR_LOOP_BEGIN:
	case DRV_GPU_IR_LOOP_END:
	case DRV_GPU_IR_SKIP_BEGIN:
	case DRV_GPU_IR_SKIP_END:
	case DRV_GPU_IR_EMIT_VERTEX:
	case DRV_GPU_IR_END_PRIMITIVE:
		return 0U;

	default:
		break;
	}

	/* Succeeded: one value. */
	return 1U;
}

/*
 * Finds, for every value, the instruction that first defines it and the
 * last one that reads it, and pairs the loop marks.
 *
 * A MOVE into a value defined before counts as a read of it as well: the
 * register must hold the loop variable until the move rewrites it.  Every
 * loop then widens the lives of the values made before it and read in it to
 * its end.  Returns EINVAL for loop marks that do not pair, ENOTSUP for
 * loops nested deeper than the code generator follows, ENOMEM.
 */
static int
xe_compile_liveness(
	struct xe_compile_state *state)
{
	const struct drv_gpu_shader_ir *ir;
	const struct drv_gpu_shader_ir_inst *inst;
	struct xe_compile_loop *loops;
	uint32_t open[COMPILE_MAX_LOOPS];
	uint32_t open_count;
	uint32_t loop_count;
	uint32_t index;
	uint32_t source;
	uint32_t source_count;
	uint32_t result;
	uint32_t result_count;
	uint32_t value;

	/* Starts with no value defined. */
	ir = state->ir;
	for (value = 0U; value < ir->value_count; value++)
		state->def_index[value] = COMPILE_NO_INDEX;

	/* Counts the loops, for the list of their extents. */
	loop_count = 0U;
	for (index = 0U; index < ir->instruction_count; index++) {
		if (ir->instructions[index].op == DRV_GPU_IR_LOOP_END)
			loop_count++;
	}

	/* Allocates the list; a shader without loops still gets one entry. */
	loops = kern_calloc(loop_count + 1U, sizeof(*loops));
	if (loops == NULL)
		return ENOMEM;

	/* Notes the readers, the definitions and the loop extents, in order. */
	open_count = 0U;
	loop_count = 0U;
	for (index = 0U; index < ir->instruction_count; index++) {
		inst = &ir->instructions[index];

		/* Notes this instruction as the latest reader of each value it reads. */
		source_count = xe_compile_operands(inst);
		for (source = 0U; source < source_count; source++) {
			value = xe_compile_source(inst, source);
			if (value < ir->value_count)
				state->last_use[value] = index;
		}

		/* A MOVE into a value defined before keeps that value alive up to it. */
		if (inst->op == DRV_GPU_IR_MOVE &&
		    inst->dst < ir->value_count &&
		    state->def_index[inst->dst] != COMPILE_NO_INDEX)
			state->last_use[inst->dst] = index;

		/* Notes the first definition of each value the instruction defines. */
		result_count = xe_compile_results(inst);
		for (result = 0U; result < result_count; result++) {
			value = inst->dst + result;
			if (value < ir->value_count && state->def_index[value] == COMPILE_NO_INDEX)
				state->def_index[value] = index;
		}

		/* A loop start opens a loop; more than the code generator follows is refused. */
		if (inst->op == DRV_GPU_IR_LOOP_BEGIN) {
			if (open_count >= COMPILE_MAX_LOOPS) {
				kern_free(loops);
				return ENOTSUP;
			}

			/* Records this loop's start in the open-loop stack. */
			open[open_count] = index;
			open_count++;
		}

		/* A loop end closes the innermost open loop. */
		if (inst->op == DRV_GPU_IR_LOOP_END) {
			if (open_count == 0U) {
				kern_free(loops);
				return EINVAL;
			}

			/* Closes the innermost loop and records its extent. */
			open_count--;
			loops[loop_count].begin = open[open_count];
			loops[loop_count].end = index;
			loop_count++;
		}
	}

	/* A loop that never ends is inconsistent IR. */
	if (open_count != 0U) {
		kern_free(loops);
		return EINVAL;
	}

	/* Widens the lives the loops read again on every pass. */
	xe_compile_widen_loops(state, loops, loop_count);
	kern_free(loops);

	/* Succeeded: every value has its extent. */
	return 0;
}

/*
 * Widens to the loop's end the life of every value made before a loop and
 * read inside it; the loops come inner first, so a value an inner loop
 * widened is widened again by the loop around it.
 */
static void
xe_compile_widen_loops(
	struct xe_compile_state *state,
	const struct xe_compile_loop *loops,
	uint32_t loop_count)
{
	uint32_t loop;
	uint32_t value;
	uint32_t begin;
	uint32_t end;

	/* Takes each loop, inner loops first. */
	for (loop = 0U; loop < loop_count; loop++) {
		begin = loops[loop].begin;
		end = loops[loop].end;

		/* Widens each value made before the loop whose last reader is inside it. */
		for (value = 0U; value < state->ir->value_count; value++) {
			if (state->def_index[value] == COMPILE_NO_INDEX)
				continue;
			if (state->def_index[value] >= begin)
				continue;
			if (state->last_use[value] > begin && state->last_use[value] < end)
				state->last_use[value] = end;
		}
	}
}

/*
 * Returns the register a value lives in.  Reading a value outside the IR,
 * or one that has no definition yet, is an error.
 */
static uint32_t
xe_compile_grf(
	struct xe_compile_state *state,
	uint32_t value)
{
	/* A value outside the IR has no register. */
	if (value >= state->ir->value_count) {
		state->error = 1;
		return state->first_value_grf;
	}

	/* A value read before its definition has no register either. */
	if (state->value_grf[value] == COMPILE_NO_GRF) {
		state->error = 1;
		return state->first_value_grf;
	}

	/* Succeeded: the value lives in this register. */
	return state->value_grf[value];
}

/*
 * Returns the operand that reads the word at byte `byte` of the push data
 * as an unsigned scalar: the same word to every channel.
 */
static struct xe_eu_reg
xe_compile_push_word(
	const struct xe_compile_state *state,
	uint32_t byte)
{
	struct xe_eu_reg word;

	/* The push data fills the target's registers one after another from its first one. */
	word = drv_xe_eu_grf_scalar(state->push_grf + byte / state->target->grf_bytes, byte % state->target->grf_bytes);
	word.type = XE_EU_TYPE_UD;

	/* Succeeded: the word, replicated. */
	return word;
}

/*
 * Gives a value the lowest free value register and returns it.  SSA: a
 * value is defined once.  None free ends the attempt.
 */
static uint32_t
xe_compile_define(
	struct xe_compile_state *state,
	uint32_t value)
{
	uint32_t grf;

	/* The value must exist in the IR. */
	if (value >= state->ir->value_count) {
		state->error = 1;
		return state->first_value_grf;
	}

	/* A value defined a second time breaks SSA. */
	if (state->value_grf[value] != COMPILE_NO_GRF) {
		state->error = 1;
		return state->first_value_grf;
	}

	/* Takes the lowest free value register. */
	grf = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return grf;

	/* Succeeded: the value lives in this register from here on. */
	state->value_grf[value] = grf;
	return grf;
}

/*
 * Takes `count` consecutive free value registers as temporaries of the
 * instruction being lowered (a message payload is consecutive registers)
 * and returns the first; the caller frees them (xe_compile_free()) before
 * the lowering ends.  None free ends the attempt.
 */
static uint32_t
xe_compile_temporaries(
	struct xe_compile_state *state,
	uint32_t count)
{
	uint32_t grf;
	uint32_t run;

	/* Takes the lowest run of `count` free value registers. */
	for (grf = state->first_value_grf; grf + count <= state->last_value_grf + 1U; grf++) {
		/* Measures how many free registers start here. */
		for (run = 0U; run < count && state->grf_busy[grf + run] == 0U; run++)
			;

		/* A run cut short by a busy register is not taken. */
		if (run != count)
			continue;

		/* Marks the run busy. */
		for (run = 0U; run < count; run++)
			state->grf_busy[grf + run] = 1U;

		/* Remembers the highest register the kernel uses. */
		if (grf + count > state->grf_high)
			state->grf_high = grf + count;

		/* Succeeded: the temporaries start here. */
		return grf;
	}

	/* No run is free: the shader is refused. */
	state->out_of_registers = 1;
	return state->first_value_grf;
}

/* Frees `count` registers from `grf` on, taken by xe_compile_temporaries(). */
static void
xe_compile_free(
	struct xe_compile_state *state,
	uint32_t grf,
	uint32_t count)
{
	uint32_t run;

	/* Marks each register free. */
	for (run = 0U; run < count; run++)
		state->grf_busy[grf + run] = 0U;
}

/*
 * Frees the registers of the values whose last reader was this instruction
 * (or that nothing reads); a loop's end also frees the values whose lives
 * the loop widened to it.
 */
static void
xe_compile_release(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t sources;
	uint32_t source;
	uint32_t value;
	uint32_t defined;

	/* Frees each source whose last reader this is. */
	sources = xe_compile_operands(inst);
	for (source = 0U; source < sources; source++) {
		value = xe_compile_source(inst, source);
		if (value < state->ir->value_count &&
		    state->last_use[value] == state->index &&
		    state->value_grf[value] != COMPILE_NO_GRF)
			state->grf_busy[state->value_grf[value]] = 0U;
	}

	/* Frees each defined value that nothing reads afterwards. */
	defined = xe_compile_results(inst);
	for (value = inst->dst;
	     defined != 0U && value < state->ir->value_count;
	     value++, defined--) {
		/* last_use stays 0 unless instruction 0 reads the value. */
		if (state->last_use[value] <= state->index && state->value_grf[value] != COMPILE_NO_GRF)
			state->grf_busy[state->value_grf[value]] = 0U;
	}

	/* Only a loop's end has values of its own to free. */
	if (inst->op != DRV_GPU_IR_LOOP_END)
		return;

	/* Frees every value whose life the loop widened to its end. */
	for (value = 0U; value < state->ir->value_count; value++) {
		if (state->last_use[value] == state->index && state->value_grf[value] != COMPILE_NO_GRF)
			state->grf_busy[state->value_grf[value]] = 0U;
	}
}

/* Lowers one IR instruction to its EU sequence. */
static void
xe_compile_instruction(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t dst;
	int sampled;

	/* Lowers by the operation. */
	switch (inst->op) {
	case DRV_GPU_IR_NOP:
		break;

	case DRV_GPU_IR_SKIP_BEGIN:
		xe_compile_skip_begin(state, inst);
		break;

	case DRV_GPU_IR_SKIP_END:
		/* The region's IF, if it has one, was closed before this. */
		break;

	case DRV_GPU_IR_CONST:
		/* A constant enters a value register as an immediate. */
		dst = xe_compile_define(state, inst->dst);
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf(dst), drv_xe_eu_imm_f(inst->immediate));
		break;

	case DRV_GPU_IR_ICONST:
	case DRV_GPU_IR_BOOL:
		/* An integer constant or a Boolean enters a value register as an integer immediate, bit for bit. */
		dst = xe_compile_define(state, inst->dst);
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_d(dst), drv_xe_eu_imm_d(inst->immediate));
		break;

	case DRV_GPU_IR_LOAD_PUSH:
		xe_compile_load_push(state, inst);
		break;

	case DRV_GPU_IR_LOAD_INPUT:
		xe_compile_load_input(state, inst);
		break;

	case DRV_GPU_IR_STORE_OUTPUT:
		if (state->ir->stage == DRV_GPU_STAGE_GEOMETRY) {
			xe_compile_geometry_store_output(state, inst);
		} else {
			xe_compile_store_output(state, inst);
		}
		break;

	case DRV_GPU_IR_LOAD_VERTEX_INPUT:
		xe_compile_load_vertex_input(state, inst);
		break;

	case DRV_GPU_IR_EMIT_VERTEX:
		xe_compile_emit_vertex(state, inst);
		break;

	case DRV_GPU_IR_END_PRIMITIVE:
		xe_compile_end_primitive(state, inst);
		break;

	case DRV_GPU_IR_KILL:
		xe_compile_kill(state, inst);
		break;

	case DRV_GPU_IR_SAMPLE:
	case DRV_GPU_IR_SAMPLE_BIAS:
	case DRV_GPU_IR_SAMPLE_LOD:
		/* The sampler messages written so far are Xe2's, so another target refuses a shader that samples. */
		sampled = xe_compile_sampler_lowered(state->target);
		if (sampled == 0) {
			state->unsupported = 1;
			break;
		}
		xe_compile_sample(state, inst);
		break;

	case DRV_GPU_IR_TEXTURE:
		/* A texture message is a sampler message too. */
		sampled = xe_compile_sampler_lowered(state->target);
		if (sampled == 0) {
			state->unsupported = 1;
			break;
		}
		xe_compile_texture(state, inst);
		break;

	case DRV_GPU_IR_DDX:
	case DRV_GPU_IR_DDX_FINE:
	case DRV_GPU_IR_DDY:
	case DRV_GPU_IR_DDY_FINE:
		xe_compile_derivative(state, inst);
		break;

	case DRV_GPU_IR_LOAD_UBO:
	case DRV_GPU_IR_LOAD_UBO_INDIRECT:
		xe_compile_load_block(state, inst);
		break;

	case DRV_GPU_IR_LOAD_STORAGE:
	case DRV_GPU_IR_STORE_STORAGE:
		xe_compile_storage(state, inst);
		break;

	case DRV_GPU_IR_LOAD_SYSTEM:
		if (state->ir->stage == DRV_GPU_STAGE_GEOMETRY) {
			xe_compile_geometry_system(state, inst);
		} else {
			xe_compile_load_system(state, inst);
		}
		break;

	case DRV_GPU_IR_ATOMIC:
		xe_compile_atomic(state, inst);
		break;

	case DRV_GPU_IR_STORAGE_SIZE:
		xe_compile_storage_size(state, inst);
		break;

	case DRV_GPU_IR_LOAD_SHARED:
	case DRV_GPU_IR_STORE_SHARED:
		xe_compile_shared(state, inst);
		break;

	case DRV_GPU_IR_FENCE:
		xe_compile_fence(state, inst->immediate);
		break;

	case DRV_GPU_IR_BARRIER:
		xe_compile_barrier(state, inst);
		break;

	case DRV_GPU_IR_FADD:
	case DRV_GPU_IR_FSUB:
	case DRV_GPU_IR_FMUL:
		xe_compile_arithmetic(state, inst);
		break;

	case DRV_GPU_IR_FNEG:
		xe_compile_negate(state, inst);
		break;

	case DRV_GPU_IR_SIN:
	case DRV_GPU_IR_COS:
	case DRV_GPU_IR_RSQ:
	case DRV_GPU_IR_RCP:
	case DRV_GPU_IR_SQRT:
	case DRV_GPU_IR_EXP2:
	case DRV_GPU_IR_LOG2:
		xe_compile_math(state, inst);
		break;

	case DRV_GPU_IR_FABS:
	case DRV_GPU_IR_FLOOR:
	case DRV_GPU_IR_FRACT:
	case DRV_GPU_IR_FTRUNC:
	case DRV_GPU_IR_FROUND_EVEN:
		xe_compile_unary(state, inst);
		break;

	case DRV_GPU_IR_FMIN:
	case DRV_GPU_IR_FMAX:
		xe_compile_minmax(state, inst);
		break;

	case DRV_GPU_IR_FLT:
	case DRV_GPU_IR_FGE:
	case DRV_GPU_IR_FEQ:
	case DRV_GPU_IR_FNEU:
		xe_compile_compare(state, inst);
		break;

	case DRV_GPU_IR_AND:
	case DRV_GPU_IR_OR:
	case DRV_GPU_IR_NOT:
		xe_compile_logic(state, inst);
		break;

	case DRV_GPU_IR_SELECT:
		xe_compile_select(state, inst);
		break;

	case DRV_GPU_IR_IADD:
	case DRV_GPU_IR_ISUB:
	case DRV_GPU_IR_INEG:
	case DRV_GPU_IR_IAND:
	case DRV_GPU_IR_IOR:
	case DRV_GPU_IR_IXOR:
	case DRV_GPU_IR_INOT:
	case DRV_GPU_IR_SHL:
	case DRV_GPU_IR_SHR:
	case DRV_GPU_IR_ASR:
		xe_compile_integer(state, inst);
		break;

	case DRV_GPU_IR_IMUL:
		xe_compile_multiply(state, inst);
		break;

	case DRV_GPU_IR_UDIV:
	case DRV_GPU_IR_UMOD:
	case DRV_GPU_IR_IDIV:
	case DRV_GPU_IR_IREM:
		xe_compile_divide(state, inst);
		break;

	case DRV_GPU_IR_I2F:
	case DRV_GPU_IR_U2F:
	case DRV_GPU_IR_F2I:
	case DRV_GPU_IR_F2U:
		xe_compile_convert(state, inst);
		break;

	case DRV_GPU_IR_ILT:
	case DRV_GPU_IR_IGE:
	case DRV_GPU_IR_ULT:
	case DRV_GPU_IR_UGE:
	case DRV_GPU_IR_IEQ:
	case DRV_GPU_IR_INE:
		xe_compile_integer_compare(state, inst);
		break;

	case DRV_GPU_IR_MOVE:
		xe_compile_move(state, inst);
		break;

	case DRV_GPU_IR_LOOP_BEGIN:
		xe_compile_loop_begin(state);
		break;

	case DRV_GPU_IR_LOOP_END:
		xe_compile_loop_end(state, inst);
		break;

	case DRV_GPU_IR_PACK_HALF:
	case DRV_GPU_IR_UNPACK_HALF:
		xe_compile_half(state, inst);
		break;

	default:
		/* An IR operation this compiler does not lower is never dropped. */
		state->unsupported = 1;
		break;
	}
}

/*
 * Sets f0.0 for the channels whose Boolean in `predicate_grf` is true (not
 * zero): what a predicated message or selection then runs on.
 */
static void
xe_compile_predicate(
	struct xe_compile_state *state,
	uint32_t predicate_grf)
{
	struct xe_eu_reg null;

	/* Compares the Boolean with zero into f0.0 alone. */
	null = drv_xe_eu_null();
	null.type = XE_EU_TYPE_D;
	drv_xe_eu_cmp(&state->code,
		      XE_EU_COND_NE,
		      XE_EU_FLAG_F0_0,
		      0,
		      null,
		      drv_xe_eu_grf_d(predicate_grf),
		      drv_xe_eu_imm_d(0U));
}

/*
 * Returns the descriptor of a flat-address LSC message of one 32-bit word
 * to each channel: the operation, the address size (XE_EU_LSC_ADDR_A32 or
 * A64), the cache control, and the payload and reply lengths in registers.
 */
static uint32_t
xe_compile_lsc(
	struct xe_compile_state *state,
	uint32_t opcode,
	uint32_t addr_size,
	uint32_t cache,
	uint32_t payload,
	uint32_t reply)
{
	struct xe_eu_lsc message;
	uint32_t descriptor;

	/* Describes the message: one D32 element to each channel at a flat address. */
	kern_memset(&message, 0, sizeof(message));
	message.opcode = opcode;
	message.addr_type = XE_EU_LSC_ADDR_FLAT;
	message.addr_size = addr_size;
	message.data_size = XE_EU_LSC_DATA_D32;
	message.vector = 1U;
	message.cache = cache;
	message.payload = payload;
	message.reply = reply;

	/* Packs it; a field out of range poisons the buffer. */
	descriptor = drv_xe_eu_lsc_desc(&state->code, &message);

	/* Succeeded: the descriptor. */
	return descriptor;
}

/*
 * Finds the push data block that holds the address of uniform `uniform`
 * (a storage buffer, or a uniform block read from memory).  Returns 1 with
 * its index, or 0 when the interface laid none out, which is inconsistent
 * IR.
 */
static int
xe_compile_address_block(
	struct xe_compile_state *state,
	uint32_t uniform,
	uint32_t *block)
{
	uint32_t index;

	/* Looks among the blocks for the one that carries the address. */
	for (index = 0U; index < state->block_count; index++) {
		if (state->block_uniform[index] == uniform && state->block_address[index] != 0U)
			break;
	}

	/* A buffer the interface did not lay out is inconsistent IR. */
	if (index == state->block_count) {
		state->error = 1;
		return 0;
	}

	/* Succeeded: the block holds the address. */
	*block = index;
	return 1;
}

/*
 * Builds in the two registers from `payload` the 64-bit address of each
 * channel: the address in block `block` of the push data plus the channel's
 * byte offset `offset` (a register, or an immediate the same for every
 * channel).
 *
 * The low word is the low word plus the offset, the high word the high word
 * plus the carry (a CMP writes -1 where the sum is below the offset, which
 * the ADD subtracts), the two interleaved: low words at the even dwords,
 * high words at the odd ones.
 */
static void
xe_compile_address(
	struct xe_compile_state *state,
	uint32_t block,
	struct xe_eu_reg offset,
	uint32_t payload)
{
	struct xe_eu_reg low;
	struct xe_eu_reg high;
	struct xe_eu_reg interleaved;
	uint32_t sum;

	/* The address's two words in the push data. */
	low = xe_compile_push_word(state, state->block_push_offset[block]);
	high = xe_compile_push_word(state, state->block_push_offset[block] + 4U);

	/* The sum and the carry take two registers of their own. */
	sum = xe_compile_temporaries(state, 2U);
	if (state->out_of_registers != 0)
		return;

	/* The low word of each address, and its carry into the high word. */
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(sum), low, offset);
	drv_xe_eu_cmp(&state->code,
		      XE_EU_COND_LT,
		      XE_EU_FLAG_F0_0,
		      0,
		      drv_xe_eu_grf_ud(sum + 1U),
		      drv_xe_eu_grf_ud(sum),
		      offset);
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(sum + 1U), high, drv_xe_eu_negate(drv_xe_eu_grf_ud(sum + 1U)));

	/* Interleaves them across the two payload registers. */
	interleaved = drv_xe_eu_grf_ud(payload);
	interleaved.hstride = XE_EU_HSTRIDE_2;
	drv_xe_eu_mov(&state->code, interleaved, drv_xe_eu_grf_ud(sum));
	interleaved.subnr = 4U;
	drv_xe_eu_mov(&state->code, interleaved, drv_xe_eu_grf_ud(sum + 1U));

	/* The sum and the carry are free again. */
	xe_compile_free(state, sum, 2U);
}

/*
 * Lowers a push-constant load: one word of the push registers, read as a
 * scalar and moved bit for bit, so an integer arrives as it was pushed.
 */
static void
xe_compile_load_push(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t dst;

	/* Not a word inside the declared push-constant bytes. */
	if ((inst->immediate & 3U) != 0U || inst->immediate + 4U > state->ir->push_bytes) {
		state->error = 1;
		return;
	}

	/* Gives the loaded value its register and moves the word in. */
	dst = xe_compile_define(state, inst->dst);
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), xe_compile_push_word(state, inst->immediate));
}

/*
 * Lowers a uniform block load: one word of the block's range in the push
 * data, read as a scalar and moved bit for bit, or a read from memory for a
 * block that did not fit or is read at an offset known only at run time.
 */
static void
xe_compile_load_block(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t block;
	uint32_t byte;
	uint32_t dst;

	/* Finds the block among the ones the push data carries. */
	for (block = 0U; block < state->block_count; block++) {
		if (state->block_uniform[block] == inst->location)
			break;
	}

	/* A block the interface did not lay out is inconsistent IR. */
	if (block >= state->block_count) {
		state->error = 1;
		return;
	}

	/* An indirect read of a pushed block is inconsistent: the interface pulls every block read so. */
	if (inst->op == DRV_GPU_IR_LOAD_UBO_INDIRECT && state->block_pulled[block] == 0U) {
		state->error = 1;
		return;
	}

	/* A pulled block is read from memory. */
	if (state->block_pulled[block] != 0U) {
		xe_compile_load_pulled(state, inst, block);
		return;
	}

	/* Refuses a word that is misaligned or outside the pushed range. */
	if ((inst->immediate & 3U) != 0U ||
	    inst->immediate < state->block_first_byte[block] ||
	    inst->immediate + 4U > state->block_first_byte[block] + state->block_bytes[block]) {
		state->error = 1;
		return;
	}

	/* Gives the loaded value its register and moves the word in from its place in the push data. */
	dst = xe_compile_define(state, inst->dst);
	byte = state->block_push_offset[block] + inst->immediate - state->block_first_byte[block];
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), xe_compile_push_word(state, byte));
}

/*
 * Lowers a uniform block load of a pulled block: the word at its constant
 * byte offset (plus, for LOAD_UBO_INDIRECT, each channel's run-time offset
 * in src[0]), read from memory by an A64 LSC load at the block's address.
 * A word past the descriptor's range reads zero, as a pushed block's bytes
 * past it do: the read runs only where the range holds the whole word.
 */
static void
xe_compile_load_pulled(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst,
	uint32_t block)
{
	struct xe_eu_reg null;
	struct xe_eu_reg place;
	struct xe_eu_reg last;
	uint32_t descriptor;
	uint32_t payload;
	uint32_t offset;
	uint32_t adjusted;
	uint32_t dst;

	/* Refuses a misaligned word, or one whose end does not fit 32 bits. */
	if ((inst->immediate & 3U) != 0U || inst->immediate > 0xFFFFFFFBU) {
		state->error = 1;
		return;
	}

	/* An indirect read's run-time offset (the parser keeps it inside the block). */
	offset = COMPILE_NO_GRF;
	if (inst->op == DRV_GPU_IR_LOAD_UBO_INDIRECT)
		offset = xe_compile_grf(state, inst->src[0]);

	/* Gives the loaded word its register, then takes the address payload and the offsets' registers. */
	dst = xe_compile_define(state, inst->dst);
	payload = xe_compile_temporaries(state, 2U);
	adjusted = xe_compile_temporaries(state, 2U);
	if (state->out_of_registers != 0)
		return;

	/*
	 * The word's byte offset in the block: the immediate, plus an indirect
	 * read's run-time offset in each channel, and the offset of its last
	 * byte for the range check.
	 */
	place = drv_xe_eu_imm_ud(inst->immediate);
	last = drv_xe_eu_imm_ud(inst->immediate + 3U);
	if (offset != COMPILE_NO_GRF) {
		drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(adjusted), drv_xe_eu_grf_ud(offset), drv_xe_eu_imm_ud(inst->immediate));
		drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(adjusted + 1U), drv_xe_eu_grf_ud(adjusted), drv_xe_eu_imm_ud(3U));
		place = drv_xe_eu_grf_ud(adjusted);
		last = drv_xe_eu_grf_ud(adjusted + 1U);
	}

	/* The word reads zero unless the read below replaces it. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_imm_ud(0U));

	/* The address of the word in each channel. */
	xe_compile_address(state, block, place, payload);

	/* Reads the word where the range holds all of it: range > its last byte. */
	null = drv_xe_eu_null();
	null.type = XE_EU_TYPE_UD;
	drv_xe_eu_cmp(&state->code,
		      XE_EU_COND_GT,
		      XE_EU_FLAG_F0_0,
		      0,
		      null,
		      xe_compile_push_word(state, state->block_push_offset[block] + COMPILE_ADDRESS_RANGE_BYTE),
		      last);
	descriptor = xe_compile_lsc(state, XE_EU_LSC_OP_LOAD, XE_EU_LSC_ADDR_A64, COMPILE_LSC_CACHE_DEFAULT, 2U, 1U);
	drv_xe_eu_send_masked(&state->code,
			      XE_EU_FLAG_F0_0,
			      drv_xe_eu_grf(dst),
			      drv_xe_eu_grf(payload),
			      drv_xe_eu_null(),
			      XE_EU_SFID_UGM,
			      descriptor,
			      0U,
			      0,
			      0);

	/* The temporaries are free again. */
	xe_compile_free(state, payload, 2U);
	xe_compile_free(state, adjusted, 2U);
}

/* Reports whether the shader reads uniform `uniform` at an offset known only at run time. */
static int
xe_compile_block_indirect(
	const struct xe_compile_state *state,
	uint32_t uniform)
{
	uint32_t index;

	/* Looks for a LOAD_UBO_INDIRECT of the block. */
	for (index = 0U; index < state->ir->instruction_count; index++) {
		if (state->ir->instructions[index].op == DRV_GPU_IR_LOAD_UBO_INDIRECT &&
		    state->ir->instructions[index].location == uniform)
			return 1;
	}

	/* Succeeded: every read of the block is at a constant offset. */
	return 0;
}

/*
 * Lowers a storage buffer word's load or store: an A64 LSC message of one
 * word to each channel at the buffer's address, which the push data
 * carries, plus the channel's byte offset.  A load or a store under a
 * predicate runs only for the channels whose predicate holds (f0.0); a
 * load's other channels keep what the register held.
 */
static void
xe_compile_storage(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg reply;
	struct xe_eu_reg data;
	uint32_t descriptor;
	uint32_t ex_descriptor;
	uint32_t block;
	uint32_t offset_grf;
	uint32_t predicate_grf;
	uint32_t payload;
	uint32_t dst;
	int found;

	/* Finds the storage buffer's address among the push data's blocks. */
	found = xe_compile_address_block(state, inst->location, &block);
	if (!found)
		return;

	/* Reads the offset, for a store the word, and the predicate of a predicated access. */
	offset_grf = xe_compile_grf(state, inst->src[0]);
	data = drv_xe_eu_null();
	predicate_grf = COMPILE_NO_GRF;
	if (inst->op == DRV_GPU_IR_STORE_STORAGE) {
		data = drv_xe_eu_grf(xe_compile_grf(state, inst->src[1]));
		if (inst->component != 0U)
			predicate_grf = xe_compile_grf(state, inst->src[2]);
	} else if (inst->component != 0U) {
		predicate_grf = xe_compile_grf(state, inst->src[1]);
	}

	/* A load's word gets its register; a store has no reply. */
	reply = drv_xe_eu_null();
	if (inst->op == DRV_GPU_IR_LOAD_STORAGE) {
		dst = xe_compile_define(state, inst->dst);
		reply = drv_xe_eu_grf(dst);
	}

	/* Takes the address payload. */
	payload = xe_compile_temporaries(state, 2U);
	if (state->out_of_registers != 0)
		return;

	/* The address of the word in each channel. */
	xe_compile_address(state, block, drv_xe_eu_grf_ud(offset_grf), payload);

	/* The message: two address registers, and a reply register for a load or a data register for a store. */
	if (inst->op == DRV_GPU_IR_LOAD_STORAGE) {
		descriptor = xe_compile_lsc(state, XE_EU_LSC_OP_LOAD, XE_EU_LSC_ADDR_A64, COMPILE_LSC_CACHE_DEFAULT, 2U, 1U);
		ex_descriptor = 0U;
	} else {
		descriptor = xe_compile_lsc(state, XE_EU_LSC_OP_STORE, XE_EU_LSC_ADDR_A64, COMPILE_LSC_CACHE_DEFAULT, 2U, 0U);
		ex_descriptor = 1U << XE_EU_EX_DESC_SRC1_LEN_SHIFT;
	}

	/* A predicated access runs where the predicate is not zero; any other for every channel. */
	if (predicate_grf != COMPILE_NO_GRF) {
		xe_compile_predicate(state, predicate_grf);
		drv_xe_eu_send_masked(&state->code,
				      XE_EU_FLAG_F0_0,
				      reply,
				      drv_xe_eu_grf(payload),
				      data,
				      XE_EU_SFID_UGM,
				      descriptor,
				      ex_descriptor,
				      0,
				      0);
	} else {
		drv_xe_eu_send(&state->code,
			       reply,
			       drv_xe_eu_grf(payload),
			       data,
			       XE_EU_SFID_UGM,
			       descriptor,
			       ex_descriptor,
			       0,
			       0);
	}

	/* The address payload is free again. */
	xe_compile_free(state, payload, 2U);
}

/*
 * Lowers a float addition, subtraction or multiplication: one ADD (a - b is
 * a + (-b), the second source negated) or MUL.
 */
static void
xe_compile_arithmetic(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg left;
	struct xe_eu_reg right;
	enum xe_eu_alu op;
	uint32_t dst;

	/* Reads both sources. */
	left = drv_xe_eu_grf(xe_compile_grf(state, inst->src[0]));
	right = drv_xe_eu_grf(xe_compile_grf(state, inst->src[1]));

	/* A subtraction adds the negated second source (operand order matters). */
	if (inst->op == DRV_GPU_IR_FSUB)
		right = drv_xe_eu_negate(right);

	/* A multiply is MUL; an add or a subtract is ADD. */
	if (inst->op == DRV_GPU_IR_FMUL) {
		op = XE_EU_MUL;
	} else {
		op = XE_EU_ADD;
	}

	/* Gives the result its register and emits the arithmetic. */
	dst = xe_compile_define(state, inst->dst);
	drv_xe_eu_alu2(&state->code, op, drv_xe_eu_grf(dst), left, right);
}

/* Lowers a negation: a MOV whose source carries the negate modifier. */
static void
xe_compile_negate(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg source;
	uint32_t dst;

	/* Reads the source negated. */
	source = drv_xe_eu_negate(drv_xe_eu_grf(xe_compile_grf(state, inst->src[0])));

	/* Gives the result its register and moves the negated source into it. */
	dst = xe_compile_define(state, inst->dst);
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf(dst), source);
}

/*
 * Lowers a one-operand math function to one math instruction: sine, cosine,
 * inverse square root, reciprocal, square root, 2^x and log2.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (fs_nir_emit_alu: frcp, fsqrt, fexp2, flog2).
 */
static void
xe_compile_math(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg source;
	enum xe_eu_math func;
	uint32_t dst;

	/* Reads the source and gives the result its register. */
	source = drv_xe_eu_grf(xe_compile_grf(state, inst->src[0]));
	dst = xe_compile_define(state, inst->dst);

	/* Chooses the math function of the IR operation. */
	if (inst->op == DRV_GPU_IR_SIN) {
		func = XE_EU_MATH_SIN;
	} else if (inst->op == DRV_GPU_IR_COS) {
		func = XE_EU_MATH_COS;
	} else if (inst->op == DRV_GPU_IR_RCP) {
		func = XE_EU_MATH_INV;
	} else if (inst->op == DRV_GPU_IR_SQRT) {
		func = XE_EU_MATH_SQRT;
	} else if (inst->op == DRV_GPU_IR_EXP2) {
		func = XE_EU_MATH_EXP;
	} else if (inst->op == DRV_GPU_IR_LOG2) {
		func = XE_EU_MATH_LOG;
	} else {
		func = XE_EU_MATH_RSQ;
	}

	/* Emits the math; its second operand is the null register. */
	drv_xe_eu_math(&state->code, func, drv_xe_eu_grf(dst), source, drv_xe_eu_null());
}

/*
 * Lowers an absolute value (a move with the abs modifier), a floor (RNDD),
 * a truncation (RNDZ), a rounding to even (RNDE) or a fraction (FRC).
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (fs_nir_emit_alu: fabs, ffloor, ftrunc, fround_even, ffract).
 */
static void
xe_compile_unary(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg source;
	uint32_t dst;

	/* Reads the source and gives the result its register. */
	source = drv_xe_eu_grf(xe_compile_grf(state, inst->src[0]));
	dst = xe_compile_define(state, inst->dst);

	/* Emits the operation. */
	if (inst->op == DRV_GPU_IR_FABS) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf(dst), drv_xe_eu_abs(source));
	} else if (inst->op == DRV_GPU_IR_FLOOR) {
		drv_xe_eu_alu1(&state->code, XE_EU_RNDD, drv_xe_eu_grf(dst), source);
	} else if (inst->op == DRV_GPU_IR_FTRUNC) {
		drv_xe_eu_alu1(&state->code, XE_EU_RNDZ, drv_xe_eu_grf(dst), source);
	} else if (inst->op == DRV_GPU_IR_FROUND_EVEN) {
		drv_xe_eu_alu1(&state->code, XE_EU_RNDE, drv_xe_eu_grf(dst), source);
	} else {
		drv_xe_eu_alu1(&state->code, XE_EU_FRC, drv_xe_eu_grf(dst), source);
	}
}

/*
 * Lowers a minimum (sel.l) or a maximum (sel.ge).
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (emit_minmax).
 */
static void
xe_compile_minmax(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg left;
	struct xe_eu_reg right;
	enum xe_eu_cond cond;
	uint32_t dst;

	/* Reads both sources and gives the result its register. */
	left = drv_xe_eu_grf(xe_compile_grf(state, inst->src[0]));
	right = drv_xe_eu_grf(xe_compile_grf(state, inst->src[1]));
	dst = xe_compile_define(state, inst->dst);

	/* The minimum keeps the source that is less, the maximum the one that is greater or equal. */
	if (inst->op == DRV_GPU_IR_FMIN) {
		cond = XE_EU_COND_LT;
	} else {
		cond = XE_EU_COND_GE;
	}

	/* Emits the selection. */
	drv_xe_eu_minmax(&state->code, cond, drv_xe_eu_grf(dst), left, right);
}

/*
 * Lowers a float comparison to CMP with a register destination, which
 * receives all ones or zero; the flag it also writes is f0.0.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (fs_nir_emit_alu: flt, fge, feq, fneu).
 */
static void
xe_compile_compare(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg left;
	struct xe_eu_reg right;
	enum xe_eu_cond cond;
	uint32_t dst;

	/* Reads both sources and gives the Boolean its register. */
	left = drv_xe_eu_grf(xe_compile_grf(state, inst->src[0]));
	right = drv_xe_eu_grf(xe_compile_grf(state, inst->src[1]));
	dst = xe_compile_define(state, inst->dst);

	/* Picks the test; only NE holds when a source is NaN, the unordered comparison of the four. */
	if (inst->op == DRV_GPU_IR_FLT) {
		cond = XE_EU_COND_LT;
	} else if (inst->op == DRV_GPU_IR_FGE) {
		cond = XE_EU_COND_GE;
	} else if (inst->op == DRV_GPU_IR_FEQ) {
		cond = XE_EU_COND_EQ;
	} else {
		cond = XE_EU_COND_NE;
	}

	/* Emits the comparison. */
	drv_xe_eu_cmp(&state->code, cond, XE_EU_FLAG_F0_0, 0, drv_xe_eu_grf(dst), left, right);
}

/* Lowers a Boolean and, or or not to the integer AND, OR or NOT of the all-ones / zero words. */
static void
xe_compile_logic(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg left;
	struct xe_eu_reg right;
	uint32_t dst;

	/* A not reads one source. */
	if (inst->op == DRV_GPU_IR_NOT) {
		left = drv_xe_eu_grf_d(xe_compile_grf(state, inst->src[0]));
		dst = xe_compile_define(state, inst->dst);
		drv_xe_eu_alu1(&state->code, XE_EU_NOT, drv_xe_eu_grf_d(dst), left);
		return;
	}

	/* Reads both sources and gives the result its register. */
	left = drv_xe_eu_grf_d(xe_compile_grf(state, inst->src[0]));
	right = drv_xe_eu_grf_d(xe_compile_grf(state, inst->src[1]));
	dst = xe_compile_define(state, inst->dst);

	/* Emits the operation. */
	if (inst->op == DRV_GPU_IR_AND) {
		drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_d(dst), left, right);
	} else {
		drv_xe_eu_alu2(&state->code, XE_EU_OR, drv_xe_eu_grf_d(dst), left, right);
	}
}

/*
 * Lowers a per-channel selection: the condition compared with zero into
 * f0.0, then a SEL predicated on it.  The selection is typed as integers so
 * a float or a Boolean passes bit for bit.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (fs_nir_emit_alu: b32csel).
 */
static void
xe_compile_select(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg taken;
	struct xe_eu_reg other;
	uint32_t condition_grf;
	uint32_t dst;

	/* Reads the condition and the two values, and gives the result its register. */
	condition_grf = xe_compile_grf(state, inst->src[0]);
	taken = drv_xe_eu_grf_d(xe_compile_grf(state, inst->src[1]));
	other = drv_xe_eu_grf_d(xe_compile_grf(state, inst->src[2]));
	dst = xe_compile_define(state, inst->dst);

	/* Sets f0.0 where the condition is true, unless the SELECT before set it for the same condition. */
	if (state->select_flag != inst->src[0] + 1U) {
		xe_compile_predicate(state, condition_grf);
		state->select_flag = inst->src[0] + 1U;
	}

	/* Takes the first value where the flag is set, the second elsewhere. */
	drv_xe_eu_select(&state->code, XE_EU_FLAG_F0_0, drv_xe_eu_grf_d(dst), taken, other);
}

/*
 * Lowers the integer addition, subtraction, negation, logic and shifts on
 * 32-bit (signed or unsigned) words: a subtraction adds the negated second
 * source, a negation moves the negated source.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (fs_nir_emit_alu: iadd, ineg, iand, ior, ixor, inot, ishl, ushr, ishr).
 */
static void
xe_compile_integer(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg left;
	struct xe_eu_reg right;
	uint32_t left_grf;
	uint32_t right_grf;
	uint32_t dst;

	/* Reads the first source. */
	left_grf = xe_compile_grf(state, inst->src[0]);
	left = drv_xe_eu_grf_d(left_grf);

	/* A negation and a complement read one source. */
	if (inst->op == DRV_GPU_IR_INEG || inst->op == DRV_GPU_IR_INOT) {
		dst = xe_compile_define(state, inst->dst);
		if (inst->op == DRV_GPU_IR_INEG) {
			drv_xe_eu_mov(&state->code, drv_xe_eu_grf_d(dst), drv_xe_eu_negate(left));
		} else {
			drv_xe_eu_alu1(&state->code, XE_EU_NOT, drv_xe_eu_grf_d(dst), left);
		}

		/* Succeeded: the one-source operation is emitted. */
		return;
	}

	/* Reads the second source and gives the result its register. */
	right_grf = xe_compile_grf(state, inst->src[1]);
	right = drv_xe_eu_grf_d(right_grf);
	dst = xe_compile_define(state, inst->dst);

	/* Emits the operation. */
	switch (inst->op) {
	case DRV_GPU_IR_IADD:
		drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_d(dst), left, right);
		break;

	case DRV_GPU_IR_ISUB:
		drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_d(dst), left, drv_xe_eu_negate(right));
		break;

	case DRV_GPU_IR_IAND:
		drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_d(dst), left, right);
		break;

	case DRV_GPU_IR_IOR:
		drv_xe_eu_alu2(&state->code, XE_EU_OR, drv_xe_eu_grf_d(dst), left, right);
		break;

	case DRV_GPU_IR_IXOR:
		drv_xe_eu_alu2(&state->code, XE_EU_XOR, drv_xe_eu_grf_d(dst), left, right);
		break;

	case DRV_GPU_IR_SHL:
		drv_xe_eu_alu2(&state->code, XE_EU_SHL, drv_xe_eu_grf_d(dst), left, right);
		break;

	case DRV_GPU_IR_SHR:
		/* A logical shift reads the word as unsigned, so zeros come in. */
		drv_xe_eu_alu2(&state->code,
			       XE_EU_SHR,
			       drv_xe_eu_grf_ud(dst),
			       drv_xe_eu_grf_ud(left_grf),
			       drv_xe_eu_grf_ud(right_grf));
		break;

	default:
		/* An arithmetic shift copies the sign bit in. */
		drv_xe_eu_alu2(&state->code, XE_EU_ASR, drv_xe_eu_grf_d(dst), left, right);
		break;
	}
}

/* Lowers a 32-bit integer multiply: the low 32 bits of the product (xe_compile_multiply_low()). */
static void
xe_compile_multiply(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t left_grf;
	uint32_t right_grf;
	uint32_t high;
	uint32_t dst;

	/* Reads both sources, gives the result its register, and takes a temporary for the high partial product. */
	left_grf = xe_compile_grf(state, inst->src[0]);
	right_grf = xe_compile_grf(state, inst->src[1]);
	dst = xe_compile_define(state, inst->dst);
	high = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;

	/* Multiplies, and frees the temporary. */
	xe_compile_multiply_low(state, dst, left_grf, right_grf, high);
	xe_compile_free(state, high, 1U);
}

/*
 * Emits dst = the low 32 bits of left * right, Xe2 having no 32 x 32-bit
 * multiply: left times the low 16 bits of right, plus, shifted up by 16,
 * left times the high 16 bits of right.  `high` is a register of the
 * caller's; `dst` and `high` must be neither source.
 *
 * Procedure referenced: Mesa 25.0.7
 * src/intel/compiler/brw_lower_integer_multiplication.cpp.
 */
static void
xe_compile_multiply_low(
	struct xe_compile_state *state,
	uint32_t dst,
	uint32_t left,
	uint32_t right,
	uint32_t high)
{
	/* The two partial products. */
	drv_xe_eu_alu2(&state->code, XE_EU_MUL, drv_xe_eu_grf_d(dst), drv_xe_eu_grf_d(left), drv_xe_eu_grf_uw_half(right, 0));
	drv_xe_eu_alu2(&state->code, XE_EU_MUL, drv_xe_eu_grf_d(high), drv_xe_eu_grf_d(left), drv_xe_eu_grf_uw_half(right, 1));

	/* The high one moves up by 16 bits and joins the low one. */
	drv_xe_eu_alu2(&state->code, XE_EU_SHL, drv_xe_eu_grf_d(high), drv_xe_eu_grf_d(high), drv_xe_eu_imm_d(16U));
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_d(dst), drv_xe_eu_grf_d(dst), drv_xe_eu_grf_d(high));
}

/*
 * Emits dst = the high 32 bits of the unsigned product left * right, from
 * the four exact 16 x 16-bit products of the halves: the high halves'
 * product, plus the high halves of the two cross products, plus the carry
 * out of the middle column.  `scratch` is the first of four registers of
 * the caller's; `dst` must be neither source.
 */
static void
xe_compile_multiply_high(
	struct xe_compile_state *state,
	uint32_t dst,
	uint32_t left,
	uint32_t right,
	uint32_t scratch)
{
	uint32_t low;
	uint32_t cross1;
	uint32_t cross2;
	uint32_t piece;

	/* The four registers: the low product, the two cross products, and a piece of one. */
	low = scratch;
	cross1 = scratch + 1U;
	cross2 = scratch + 2U;
	piece = scratch + 3U;

	/* The four products of the halves. */
	drv_xe_eu_alu2(&state->code, XE_EU_MUL, drv_xe_eu_grf_ud(low), drv_xe_eu_grf_uw_half(left, 0), drv_xe_eu_grf_uw_half(right, 0));
	drv_xe_eu_alu2(&state->code, XE_EU_MUL, drv_xe_eu_grf_ud(cross1), drv_xe_eu_grf_uw_half(left, 1), drv_xe_eu_grf_uw_half(right, 0));
	drv_xe_eu_alu2(&state->code, XE_EU_MUL, drv_xe_eu_grf_ud(cross2), drv_xe_eu_grf_uw_half(left, 0), drv_xe_eu_grf_uw_half(right, 1));
	drv_xe_eu_alu2(&state->code, XE_EU_MUL, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_uw_half(left, 1), drv_xe_eu_grf_uw_half(right, 1));

	/* The middle column: the low product's high half and the cross products' low halves. */
	drv_xe_eu_alu2(&state->code, XE_EU_SHR, drv_xe_eu_grf_ud(low), drv_xe_eu_grf_ud(low), drv_xe_eu_imm_ud(16U));
	drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_ud(piece), drv_xe_eu_grf_ud(cross1), drv_xe_eu_imm_ud(0xFFFFU));
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(low), drv_xe_eu_grf_ud(low), drv_xe_eu_grf_ud(piece));
	drv_xe_eu_alu2(&state->code, XE_EU_AND, drv_xe_eu_grf_ud(piece), drv_xe_eu_grf_ud(cross2), drv_xe_eu_imm_ud(0xFFFFU));
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(low), drv_xe_eu_grf_ud(low), drv_xe_eu_grf_ud(piece));

	/* The high column: the cross products' high halves and the middle column's carry join the high product. */
	drv_xe_eu_alu2(&state->code, XE_EU_SHR, drv_xe_eu_grf_ud(cross1), drv_xe_eu_grf_ud(cross1), drv_xe_eu_imm_ud(16U));
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(cross1));
	drv_xe_eu_alu2(&state->code, XE_EU_SHR, drv_xe_eu_grf_ud(cross2), drv_xe_eu_grf_ud(cross2), drv_xe_eu_imm_ud(16U));
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(cross2));
	drv_xe_eu_alu2(&state->code, XE_EU_SHR, drv_xe_eu_grf_ud(low), drv_xe_eu_grf_ud(low), drv_xe_eu_imm_ud(16U));
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(low));
}

/*
 * Lowers an integer division or remainder.  Xe2's math unit divides no
 * integers, so the quotient is worked out from a float reciprocal of the
 * divisor and corrected in integers (xe_compile_divide_unsigned()).  A
 * signed one divides the magnitudes and gives the quotient the sign of the
 * operands' product, the remainder the dividend's sign.  A zero divisor is
 * left undefined, as SPIR-V leaves it.
 *
 * Procedure referenced: Mesa 25.0.7 src/compiler/nir/nir_lower_idiv.c
 * (emit_idiv), src/intel/compiler/brw_nir.c (integer division lowered from
 * Gen12.5 on).
 */
static void
xe_compile_divide(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg null;
	struct xe_eu_reg sign;
	uint32_t dividend_grf;
	uint32_t divisor_grf;
	uint32_t magnitudes;
	uint32_t scratch;
	uint32_t dst;
	int is_signed;
	int remainder;

	/* Reads the dividend and the divisor and gives the result its register. */
	dividend_grf = xe_compile_grf(state, inst->src[0]);
	divisor_grf = xe_compile_grf(state, inst->src[1]);
	dst = xe_compile_define(state, inst->dst);

	/* The division's registers, and two for a signed division's magnitudes. */
	scratch = xe_compile_temporaries(state, COMPILE_DIVIDE_TEMPORARIES);
	magnitudes = xe_compile_temporaries(state, 2U);
	if (state->out_of_registers != 0)
		return;

	/* Which result, and whether the operands are signed. */
	remainder = 0;
	if (inst->op == DRV_GPU_IR_UMOD || inst->op == DRV_GPU_IR_IREM)
		remainder = 1;
	is_signed = 0;
	if (inst->op == DRV_GPU_IR_IDIV || inst->op == DRV_GPU_IR_IREM)
		is_signed = 1;

	/* An unsigned division divides the operands as they are. */
	if (!is_signed) {
		xe_compile_divide_unsigned(state, dst, dividend_grf, divisor_grf, remainder, scratch);
		xe_compile_free(state, scratch, COMPILE_DIVIDE_TEMPORARIES);
		xe_compile_free(state, magnitudes, 2U);
		return;
	}

	/* A signed one divides the magnitudes. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_d(magnitudes), drv_xe_eu_abs(drv_xe_eu_grf_d(dividend_grf)));
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_d(magnitudes + 1U), drv_xe_eu_abs(drv_xe_eu_grf_d(divisor_grf)));
	xe_compile_divide_unsigned(state, dst, magnitudes, magnitudes + 1U, remainder, scratch);

	/* The sign that decides: the dividend's for a remainder, the operands' product's for a quotient. */
	sign = drv_xe_eu_grf_d(dividend_grf);
	if (!remainder) {
		drv_xe_eu_alu2(&state->code, XE_EU_XOR, drv_xe_eu_grf_d(scratch), drv_xe_eu_grf_d(dividend_grf), drv_xe_eu_grf_d(divisor_grf));
		sign = drv_xe_eu_grf_d(scratch);
	}

	/* Negates the result where that sign is negative. */
	null = drv_xe_eu_null();
	null.type = XE_EU_TYPE_D;
	drv_xe_eu_cmp(&state->code, XE_EU_COND_LT, XE_EU_FLAG_F0_0, 0, null, sign, drv_xe_eu_imm_d(0U));
	drv_xe_eu_select(&state->code, XE_EU_FLAG_F0_0, drv_xe_eu_grf_d(dst), drv_xe_eu_negate(drv_xe_eu_grf_d(dst)), drv_xe_eu_grf_d(dst));

	/* The registers are free again. */
	xe_compile_free(state, scratch, COMPILE_DIVIDE_TEMPORARIES);
	xe_compile_free(state, magnitudes, 2U);
}

/*
 * Emits dst = dividend / divisor, or with `remainder` dividend % divisor,
 * unsigned, into a register that is neither operand.  `scratch` is the
 * first of COMPILE_DIVIDE_TEMPORARIES registers of the caller's.
 *
 * The reciprocal 2^32 / divisor is estimated from the float reciprocal and
 * refined once; the quotient is the high word of dividend times it, short by
 * at most two, which two corrections add back, the remainder following.
 *
 * Procedure referenced: Mesa 25.0.7 src/compiler/nir/nir_lower_idiv.c
 * (emit_udiv).
 */
static void
xe_compile_divide_unsigned(
	struct xe_compile_state *state,
	uint32_t dst,
	uint32_t dividend,
	uint32_t divisor,
	int remainder,
	uint32_t scratch)
{
	struct xe_eu_reg null;
	uint32_t reciprocal;
	uint32_t product;
	uint32_t quotient;
	uint32_t rest;
	uint32_t pieces;
	uint32_t step;

	/* The registers: the reciprocal, a product, the quotient, the rest, and four for the high products. */
	reciprocal = scratch;
	product = scratch + 1U;
	quotient = scratch + 2U;
	rest = scratch + 3U;
	pieces = scratch + 4U;

	/* The first estimate: the float reciprocal of the divisor, scaled to 2^32 - 512 and made an integer. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf(reciprocal), drv_xe_eu_grf_ud(divisor));
	drv_xe_eu_math(&state->code, XE_EU_MATH_INV, drv_xe_eu_grf(reciprocal), drv_xe_eu_grf(reciprocal), drv_xe_eu_null());
	drv_xe_eu_alu2(&state->code, XE_EU_MUL, drv_xe_eu_grf(reciprocal), drv_xe_eu_grf(reciprocal), drv_xe_eu_imm_f(COMPILE_RECIPROCAL_SCALE));
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(reciprocal), drv_xe_eu_grf(reciprocal));

	/* Refines it: reciprocal += high(reciprocal * (reciprocal * -divisor)). */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_d(rest), drv_xe_eu_negate(drv_xe_eu_grf_d(divisor)));
	xe_compile_multiply_low(state, product, reciprocal, rest, quotient);
	xe_compile_multiply_high(state, quotient, reciprocal, product, pieces);
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_ud(reciprocal), drv_xe_eu_grf_ud(reciprocal), drv_xe_eu_grf_ud(quotient));

	/* The quotient's estimate, and the rest the dividend leaves past it. */
	xe_compile_multiply_high(state, quotient, dividend, reciprocal, pieces);
	xe_compile_multiply_low(state, rest, quotient, divisor, product);
	drv_xe_eu_alu2(&state->code, XE_EU_ADD, drv_xe_eu_grf_d(rest), drv_xe_eu_grf_d(dividend), drv_xe_eu_negate(drv_xe_eu_grf_d(rest)));

	/* Twice: where the rest still reaches the divisor, one more in the quotient and one divisor less in the rest. */
	null = drv_xe_eu_null();
	null.type = XE_EU_TYPE_UD;
	for (step = 0U; step < 2U; step++) {
		drv_xe_eu_cmp(&state->code, XE_EU_COND_GE, XE_EU_FLAG_F0_0, 0, null, drv_xe_eu_grf_ud(rest), drv_xe_eu_grf_ud(divisor));
		drv_xe_eu_alu2_masked(&state->code, XE_EU_FLAG_F0_0, XE_EU_ADD, drv_xe_eu_grf_ud(quotient), drv_xe_eu_grf_ud(quotient), drv_xe_eu_imm_ud(1U));
		drv_xe_eu_alu2_masked(&state->code,
				      XE_EU_FLAG_F0_0,
				      XE_EU_ADD,
				      drv_xe_eu_grf_d(rest),
				      drv_xe_eu_grf_d(rest),
				      drv_xe_eu_negate(drv_xe_eu_grf_d(divisor)));
	}

	/* Keeps the result asked for. */
	if (remainder) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(rest));
	} else {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(quotient));
	}
}

/*
 * Lowers a conversion between floats and integers: a MOV from one type to
 * the other, which rounds a float toward zero when it becomes an integer.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (fs_nir_emit_alu: i2f, u2f, f2i, f2u).
 */
static void
xe_compile_convert(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t source_grf;
	uint32_t dst;

	/* Reads the source and gives the result its register. */
	source_grf = xe_compile_grf(state, inst->src[0]);
	dst = xe_compile_define(state, inst->dst);

	/* Moves across the types. */
	if (inst->op == DRV_GPU_IR_I2F) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf(dst), drv_xe_eu_grf_d(source_grf));
	} else if (inst->op == DRV_GPU_IR_U2F) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf(dst), drv_xe_eu_grf_ud(source_grf));
	} else if (inst->op == DRV_GPU_IR_F2I) {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_d(dst), drv_xe_eu_grf(source_grf));
	} else {
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf(source_grf));
	}
}

/*
 * Lowers an integer comparison to CMP with a register destination, the
 * sources read as signed or as unsigned words.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_fs_nir.cpp
 * (fs_nir_emit_alu: ilt, ige, ult, uge, ieq, ine).
 */
static void
xe_compile_integer_compare(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg left;
	struct xe_eu_reg right;
	enum xe_eu_cond cond;
	uint32_t left_grf;
	uint32_t right_grf;
	uint32_t dst;

	/* Reads both sources, as unsigned words for an unsigned comparison. */
	left_grf = xe_compile_grf(state, inst->src[0]);
	right_grf = xe_compile_grf(state, inst->src[1]);
	if (inst->op == DRV_GPU_IR_ULT || inst->op == DRV_GPU_IR_UGE) {
		left = drv_xe_eu_grf_ud(left_grf);
		right = drv_xe_eu_grf_ud(right_grf);
	} else {
		left = drv_xe_eu_grf_d(left_grf);
		right = drv_xe_eu_grf_d(right_grf);
	}

	/* Gives the Boolean its register. */
	dst = xe_compile_define(state, inst->dst);

	/* Picks the test. */
	if (inst->op == DRV_GPU_IR_ILT || inst->op == DRV_GPU_IR_ULT) {
		cond = XE_EU_COND_LT;
	} else if (inst->op == DRV_GPU_IR_IGE || inst->op == DRV_GPU_IR_UGE) {
		cond = XE_EU_COND_GE;
	} else if (inst->op == DRV_GPU_IR_IEQ) {
		cond = XE_EU_COND_EQ;
	} else {
		cond = XE_EU_COND_NE;
	}

	/* Emits the comparison. */
	drv_xe_eu_cmp(&state->code, cond, XE_EU_FLAG_F0_0, 0, drv_xe_eu_grf_d(dst), left, right);
}

/*
 * Lowers a MOVE: the source's bits into the destination's register, which
 * a loop variable keeps from the move before its loop to its last use.
 */
static void
xe_compile_move(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t source_grf;
	uint32_t dst;

	/* Reads the source. */
	source_grf = xe_compile_grf(state, inst->src[0]);

	/* The destination keeps the register it has; the first move gives it one. */
	if (inst->dst < state->ir->value_count && state->value_grf[inst->dst] != COMPILE_NO_GRF) {
		dst = state->value_grf[inst->dst];
	} else {
		dst = xe_compile_define(state, inst->dst);
	}

	/* Moves the bits. */
	drv_xe_eu_mov(&state->code, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(source_grf));
}

/*
 * Lowers the half-float packing.  A float destination must keep each
 * channel's bytes where the source has them (Xe2 refuses a region that
 * moves them, but for a scalar), so a conversion only ever writes or reads
 * the low half of each 32-bit channel: a pack converts the first float into
 * the low halves in place and the second into the low halves of a
 * temporary, whose halves an integer move then shifts into the high halves;
 * an unpack of the high half first shifts it down in integers.
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_lower_pack.cpp,
 * brw_eu_validate.c (the region restriction from Gen12.5 on).
 */
static void
xe_compile_half(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	struct xe_eu_reg halves;
	uint32_t low_grf;
	uint32_t high_grf;
	uint32_t temporary;
	uint32_t dst;

	/* An unpack converts one half of each channel. */
	if (inst->op == DRV_GPU_IR_UNPACK_HALF) {
		low_grf = xe_compile_grf(state, inst->src[0]);
		dst = xe_compile_define(state, inst->dst);

		/* The high half is shifted down into the destination first, so the conversion reads low halves. */
		halves = drv_xe_eu_grf_region(low_grf, 0U, XE_EU_TYPE_HF, XE_EU_VSTRIDE_16, XE_EU_WIDTH_8, XE_EU_HSTRIDE_2);
		if ((inst->component & 1U) != 0U) {
			drv_xe_eu_alu2(&state->code, XE_EU_SHR, drv_xe_eu_grf_ud(dst), drv_xe_eu_grf_ud(low_grf), drv_xe_eu_imm_ud(16U));
			halves.nr = dst;
		}

		/* Converts the low halves into floats. */
		drv_xe_eu_mov(&state->code, drv_xe_eu_grf(dst), halves);
		return;
	}

	/* Reads both floats, gives the packed word its register, and takes a temporary for the second. */
	low_grf = xe_compile_grf(state, inst->src[0]);
	high_grf = xe_compile_grf(state, inst->src[1]);
	dst = xe_compile_define(state, inst->dst);
	temporary = xe_compile_temporaries(state, 1U);
	if (state->out_of_registers != 0)
		return;

	/* Converts the first into the low halves, the second into the temporary's low halves. */
	drv_xe_eu_mov(&state->code,
		      drv_xe_eu_grf_region(dst, 0U, XE_EU_TYPE_HF, XE_EU_VSTRIDE_16, XE_EU_WIDTH_8, XE_EU_HSTRIDE_2),
		      drv_xe_eu_grf(low_grf));
	drv_xe_eu_mov(&state->code,
		      drv_xe_eu_grf_region(temporary, 0U, XE_EU_TYPE_HF, XE_EU_VSTRIDE_16, XE_EU_WIDTH_8, XE_EU_HSTRIDE_2),
		      drv_xe_eu_grf(high_grf));

	/* Moves the temporary's low halves into the high halves, as raw words. */
	drv_xe_eu_mov(&state->code,
		      drv_xe_eu_grf_region(dst, 2U, XE_EU_TYPE_UW, XE_EU_VSTRIDE_16, XE_EU_WIDTH_8, XE_EU_HSTRIDE_2),
		      drv_xe_eu_grf_uw_half(temporary, 0));

	/* The temporary is free again. */
	xe_compile_free(state, temporary, 1U);
}

/* Lowers the start of a loop: remembers where the WHILE at its end jumps back to. */
static void
xe_compile_loop_begin(
	struct xe_compile_state *state)
{
	/* Loops nested deeper than the stack were refused by the liveness pass. */
	if (state->loop_depth >= COMPILE_MAX_LOOPS) {
		state->error = 1;
		return;
	}

	/* The next instruction is the first of the loop's body. */
	state->loop_tops[state->loop_depth] = drv_xe_eu_position(&state->code);
	state->loop_depth++;
}

/*
 * Lowers the end of a loop: f0.0 set where the Boolean holds, then a WHILE
 * on it back to the loop's first instruction.  The channels whose Boolean
 * is false stop running the loop; the loop ends when none goes round again.
 */
static void
xe_compile_loop_end(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t condition_grf;
	uint32_t here;
	uint32_t kept;
	uint32_t index;

	/* A loop end with no loop open was refused by the liveness pass. */
	if (state->loop_depth == 0U) {
		state->error = 1;
		return;
	}

	/* Sets f0.0 where the Boolean of the channels that go round again is true. */
	condition_grf = xe_compile_grf(state, inst->src[0]);
	xe_compile_predicate(state, condition_grf);

	/* Jumps back for those channels, and closes the loop. */
	state->loop_depth--;
	here = drv_xe_eu_position(&state->code);
	drv_xe_eu_while(&state->code, XE_EU_FLAG_F0_0, state->loop_tops[state->loop_depth]);

	/* Points the JIP of the loop body's ENDIFs at the WHILE, and drops them from the list. */
	kept = 0U;
	for (index = 0U; index < state->endif_count; index++) {
		if (state->endif_depth[index] == state->loop_depth + 1U) {
			drv_xe_eu_patch_endif(&state->code, state->endif_position[index], here);
			continue;
		}

		/* An ENDIF of an outer loop stays for that loop's WHILE. */
		state->endif_position[kept] = state->endif_position[index];
		state->endif_depth[kept] = state->endif_depth[index];
		kept++;
	}

	/* Only the outer loops' ENDIFs are left. */
	state->endif_count = kept;
}

/*
 * Opens an IF on "any channel's `predicate` is true" and returns its
 * position: f0.0 set per channel, its sixteen bits copied into a temporary
 * register's dword, and f0.0 set again on every channel where that dword is
 * not zero.  Every channel the execution mask enables then runs the IF's
 * body or none does, so a body with derivatives (a sample, DDX) sees its
 * whole quad, and a thread with no channel in the predicate jumps to the
 * ENDIF.
 */
static uint32_t
xe_compile_if_any(
	struct xe_compile_state *state,
	uint32_t predicate)
{
	struct xe_eu_reg null;
	struct xe_eu_reg word;
	uint32_t predicate_grf;
	uint32_t temporary;
	uint32_t position;

	/* f0.0 where the predicate is true; cleared first, since a comparison leaves the bits of inactive channels as they were. */
	predicate_grf = xe_compile_grf(state, predicate);
	drv_xe_eu_flag_clear(&state->code, XE_EU_FLAG_F0_0);
	xe_compile_predicate(state, predicate_grf);

	/* The flag's bits as one dword, then f0.0 on every channel when any bit is set. */
	temporary = xe_compile_temporaries(state, 1U);
	drv_xe_eu_flag_store(&state->code, XE_EU_FLAG_F0_0, temporary, 0U);
	word = drv_xe_eu_grf_scalar(temporary, 0U);
	word.type = XE_EU_TYPE_UD;
	null = drv_xe_eu_null();
	null.type = XE_EU_TYPE_UD;
	drv_xe_eu_cmp(&state->code, XE_EU_COND_NE, XE_EU_FLAG_F0_0, 0, null, word, drv_xe_eu_imm_ud(0U));
	xe_compile_free(state, temporary, 1U);

	/* The IF on it. */
	position = drv_xe_eu_if(&state->code, XE_EU_FLAG_F0_0);

	/* Succeeded: the IF waits for its ENDIF. */
	return position;
}

/*
 * Lowers a SKIP_BEGIN: for a region a thread may jump over, and long enough
 * to be worth it, the constants in it that are read after it, then an IF
 * every channel takes when any channel is in the predicate
 * (xe_compile_if_any()).  The region's body then runs for every channel, as
 * it would without the IF, and a thread none of whose channels is in the
 * predicate jumps to the ENDIF.
 */
static void
xe_compile_skip_begin(
	struct xe_compile_state *state,
	const struct drv_gpu_shader_ir_inst *inst)
{
	uint32_t index;
	uint32_t end;

	/* A region that was not proven, or one in a loop with no room left for its ENDIF, runs as it is. */
	end = state->skip_ok[state->index];
	if (end == 0U || state->skip_active != 0)
		return;
	if (state->loop_depth != 0U && state->endif_count >= COMPILE_MAX_LOOP_SKIPS)
		return;

	/* So does one too short to be worth its IF. */
	if (end - state->index - 1U < COMPILE_SKIP_MIN_INSTRUCTIONS)
		return;

	/* The constants a thread that jumps needs as well. */
	for (index = state->index + 1U; index < end; index++) {
		if (state->skip_ok[index] != 0U)
			xe_compile_instruction(state, &state->ir->instructions[index]);
	}

	/* Opens the IF that the instruction at the region's end closes. */
	state->skip_if = xe_compile_if_any(state, inst->src[0]);
	state->skip_end = end;
	state->skip_active = 1;
}

/* Closes a region with an IF: its ENDIF, the IF pointed at it, and an ENDIF in a loop kept for the WHILE. */
static void
xe_compile_skip_close(
	struct xe_compile_state *state)
{
	uint32_t endif_position;

	/* Places the ENDIF and points the IF at it. */
	endif_position = drv_xe_eu_endif(&state->code);
	drv_xe_eu_patch_if(&state->code, state->skip_if, endif_position);
	state->skip_active = 0;

	/* What the region left in f0.0 is not known to a selection after it. */
	state->select_flag = 0U;

	/* An ENDIF inside a loop is pointed at the loop's WHILE when it is placed. */
	if (state->loop_depth != 0U) {
		state->endif_position[state->endif_count] = endif_position;
		state->endif_depth[state->endif_count] = state->loop_depth;
		state->endif_count++;
	}
}

/*
 * Lays out what the shader reads and writes: the push data, then the
 * stage's payload, which fixes the registers the values are given.  A stage
 * this compiler has no lowering for is refused.
 */
static void
xe_compile_interface(
	struct xe_compile_state *state)
{
	/* Lays out the push data: the push constants, then the uniform blocks and the addresses. */
	xe_compile_blocks(state);
	if (state->unsupported != 0)
		return;

	/* The stage's payload. */
	if (state->ir->stage == DRV_GPU_STAGE_COMPUTE) {
		xe_compile_compute_interface(state);
	} else if (state->ir->stage == DRV_GPU_STAGE_GEOMETRY) {
		xe_compile_geometry_interface(state);
	} else if (state->ir->stage == DRV_GPU_STAGE_VERTEX || state->ir->stage == DRV_GPU_STAGE_FRAGMENT) {
		xe_compile_graphics_interface(state);
	} else {
		state->unsupported = 1;
		return;
	}
	if (state->unsupported != 0)
		return;

	/* A payload that leaves no value register runs out of registers. */
	if (state->first_value_grf > state->last_value_grf)
		state->out_of_registers = 1;
	state->grf_high = state->first_value_grf;
}

/*
 * Lays out the push data: the push constants, then each uniform block the
 * shader reads (its range widened to whole 32-byte units) and each storage
 * buffer's address.  A uniform block read at an offset known only at run
 * time, and the largest pushed blocks while the push data would pass
 * XE_SHADER_MAX_PUSH_BYTES, are read from memory: the push data then holds
 * their address.
 */
static void
xe_compile_blocks(
	struct xe_compile_state *state)
{
	const struct drv_gpu_shader_ir_uniform *uniform;
	uint32_t index;
	uint32_t first;
	uint32_t end;
	uint32_t bytes;
	uint32_t total;
	uint32_t largest;
	uint32_t largest_bytes;

	/* The push constants come first, ending on a multiple of 16 bytes. */
	state->push_constant_bytes = (state->ir->push_bytes + COMPILE_PUSH_CONSTANT_ALIGN - 1U) & ~(COMPILE_PUSH_CONSTANT_ALIGN - 1U);
	bytes = state->push_constant_bytes;

	/* Lists each uniform block that is read, and each storage buffer's address, with the bytes it takes when pushed. */
	for (index = 0U; index < state->ir->uniform_count; index++) {
		uniform = &state->ir->uniforms[index];
		if (uniform->kind != DRV_GPU_IR_UNIFORM_STORAGE &&
		    (uniform->kind != DRV_GPU_IR_UNIFORM_BLOCK || uniform->size == 0U))
			continue;

		/* More blocks than a binary describes are refused. */
		if (state->block_count >= XE_SHADER_MAX_BLOCKS) {
			state->unsupported = 1;
			return;
		}

		/* The block's range, widened to whole units; a storage buffer's address takes its own few bytes. */
		first = uniform->offset & ~(COMPILE_BLOCK_UNIT_BYTES - 1U);
		end = (uniform->offset + uniform->size + COMPILE_BLOCK_UNIT_BYTES - 1U) & ~(COMPILE_BLOCK_UNIT_BYTES - 1U);
		state->block_address[state->block_count] = 0U;
		state->block_pulled[state->block_count] = 0U;
		if (uniform->kind == DRV_GPU_IR_UNIFORM_STORAGE) {
			first = 0U;
			end = COMPILE_ADDRESS_BYTES;
			state->block_address[state->block_count] = 1U;
		}

		/* Records the block's range; where it lands in the push data is decided below. */
		state->block_uniform[state->block_count] = index;
		state->block_first_byte[state->block_count] = first;
		state->block_bytes[state->block_count] = end - first;
		state->block_count++;
	}

	/* A block read at an offset known only at run time is read from memory. */
	for (index = 0U; index < state->block_count; index++) {
		if (state->block_address[index] != 0U)
			continue;
		if (!xe_compile_block_indirect(state, state->block_uniform[index]))
			continue;
		state->block_address[index] = 1U;
		state->block_pulled[index] = 1U;
		state->block_first_byte[index] = 0U;
		state->block_bytes[index] = COMPILE_ADDRESS_BYTES;
	}

	/* Pulls the largest pushed uniform block while the push data would be too large. */
	for (;;) {
		/* Adds up what the push data would hold now. */
		total = bytes;
		for (index = 0U; index < state->block_count; index++)
			total += state->block_bytes[index];
		if (total <= XE_SHADER_MAX_PUSH_BYTES)
			break;

		/*
		 * Finds the largest uniform block still pushed; a storage image's
		 * shape stays pushed, because the caller fills it from the view,
		 * not from memory it could point at.
		 */
		largest = state->block_count;
		largest_bytes = 0U;
		for (index = 0U; index < state->block_count; index++) {
			if (state->block_address[index] != 0U)
				continue;
			if ((state->ir->uniforms[state->block_uniform[index]].binding & DRV_GPU_SPIRV_IMAGE_INFO_BINDING) != 0U)
				continue;
			if (state->block_bytes[index] <= largest_bytes)
				continue;
			largest = index;
			largest_bytes = state->block_bytes[index];
		}

		/* Push constants and addresses alone past the room are refused. */
		if (largest == state->block_count) {
			state->unsupported = 1;
			return;
		}

		/* The block is read from memory: the push data holds its address and range. */
		state->block_address[largest] = 1U;
		state->block_pulled[largest] = 1U;
		state->block_first_byte[largest] = 0U;
		state->block_bytes[largest] = COMPILE_ADDRESS_BYTES;
	}

	/* Places each block after what comes before it. */
	for (index = 0U; index < state->block_count; index++) {
		state->block_push_offset[index] = bytes;
		bytes += state->block_bytes[index];
	}

	/* The push data takes whole registers. */
	state->push_regs = (bytes + state->target->grf_bytes - 1U) / state->target->grf_bytes;
}

/* Emits what the stage does before the shader's first instruction. */
static void
xe_compile_prologue(
	struct xe_compile_state *state)
{
	/* A compute thread reads its push data and its own data; a vertex or fragment thread readies its outputs. */
	if (state->ir->stage == DRV_GPU_STAGE_COMPUTE) {
		xe_compile_compute_prologue(state);
	} else if (state->ir->stage == DRV_GPU_STAGE_GEOMETRY) {
		xe_compile_geometry_prologue(state);
	} else {
		xe_compile_graphics_prologue(state);
	}
}

/* Emits the end of the thread. */
static void
xe_compile_terminate(
	struct xe_compile_state *state)
{
	/* A compute thread has nothing to write out; a vertex thread writes its VUE, a fragment thread its colours. */
	if (state->ir->stage == DRV_GPU_STAGE_COMPUTE) {
		xe_compile_terminate_compute(state);
	} else if (state->ir->stage == DRV_GPU_STAGE_VERTEX) {
		xe_compile_terminate_vertex(state);
	} else if (state->ir->stage == DRV_GPU_STAGE_GEOMETRY) {
		xe_compile_terminate_geometry(state);
	} else {
		xe_compile_terminate_fragment(state);
	}
}

/* Records in the binary what a dispatch has to program around the kernel. */
static void
xe_compile_describe(
	const struct xe_compile_state *state,
	struct xe_shader_binary *binary)
{
	const struct drv_gpu_shader_ir_uniform *uniform;
	uint32_t block;

	/* The registers -- every thread ends from r127 -- and the push data. */
	binary->grf_used = COMPILE_MAX_GRF + 1U;
	binary->push_regs = state->push_regs;
	binary->push_constant_bytes = state->push_constant_bytes;

	/* The uniform blocks and where they land in the push data. */
	binary->block_count = state->block_count;
	for (block = 0U; block < state->block_count; block++) {
		uniform = &state->ir->uniforms[state->block_uniform[block]];
		binary->blocks[block].set = uniform->set;
		binary->blocks[block].binding = uniform->binding;
		binary->blocks[block].element = uniform->element;
		binary->blocks[block].offset = state->block_first_byte[block];
		binary->blocks[block].bytes = state->block_bytes[block];
		binary->blocks[block].push_offset = state->block_push_offset[block];
		binary->blocks[block].address = state->block_address[block];
		binary->blocks[block].pulled = state->block_pulled[block];
	}

	/* The sampled images, which a kernel of any stage may read. */
	xe_compile_describe_samplers(state, binary);

	/* A compute shader has a workgroup; a vertex or fragment shader its interface. */
	if (state->ir->stage == DRV_GPU_STAGE_COMPUTE) {
		xe_compile_describe_compute(state, binary);
	} else if (state->ir->stage == DRV_GPU_STAGE_GEOMETRY) {
		xe_compile_describe_geometry(state, binary);
	} else {
		xe_compile_describe_graphics(state, binary);
	}
}

/* Records the sampled images a kernel reads, in the order it numbers them. */
static void
xe_compile_describe_samplers(
	const struct xe_compile_state *state,
	struct xe_shader_binary *binary)
{
	const struct drv_gpu_shader_ir_uniform *uniform;
	uint32_t index;

	/* The sampled images in the order the kernel numbers them. */
	for (index = 0U; index < state->ir->uniform_count; index++) {
		uniform = &state->ir->uniforms[index];
		if (uniform->kind != DRV_GPU_IR_UNIFORM_SAMPLED_IMAGE)
			continue;
		if (binary->sampler_count >= XE_SHADER_MAX_SAMPLERS)
			break;
		binary->sampler_set[binary->sampler_count] = uniform->set;
		binary->sampler_binding[binary->sampler_count] = uniform->binding;
		binary->sampler_element[binary->sampler_count] = uniform->element;
		binary->sampler_count++;
	}
}

/* The compute part of the code generator. */
#include "compile-compute.inc"

/* The vertex and fragment part of the code generator. */
#include "compile-graphics.inc"

/* The geometry part of the code generator. */
#include "compile-geometry.inc"
