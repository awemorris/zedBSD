/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A logical ring context (LRC) and the commands the driver writes into a
 * context's ring.
 *
 * A context's image is a page of per-process status (the context's own
 * hardware status page: the seqno the ring's jobs write lives there) and
 * then the engine's register state, which the engine loads when the
 * context starts and saves when it stops.  The register state opens with
 * register loads whose offsets the driver writes (their values are the
 * context's ring, its timestamps and its page tables); the rest is saved
 * and restored by the engine.  An image recorded once per engine class
 * after the engine ran a context (the golden image) is where every later
 * context of the class starts from.
 *
 * Nothing here touches hardware: the functions fill words the caller
 * places in memory, so the host tests use them as they are.
 */

#ifndef DRIVERS_GPU_XE_LRC_H
#define DRIVERS_GPU_XE_LRC_H

#include <stddef.h>
#include <stdint.h>

/*
 * The hardware's engine classes, as its interrupt identities and its
 * engine ID registers number them.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_hw_engine_types.h
 * (enum xe_engine_class).
 */
#define XE_HW_CLASS_RENDER		0U
#define XE_HW_CLASS_VIDEO		1U
#define XE_HW_CLASS_ENHANCE		2U
#define XE_HW_CLASS_COPY		3U
#define XE_HW_CLASS_OTHER		4U
#define XE_HW_CLASS_COMPUTE		5U
#define XE_HW_CLASS_COUNT		6U

/*
 * The per-process status page at the start of an image, and where the
 * driver keeps the seqno of the context's last finished job in it.  The
 * render engine's cache flushes write a scratch word of the page.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (LRC_PPHWSP_SIZE, LRC_SEQNO_PPHWSP_OFFSET) and drivers/gpu/drm/xe/xe_lrc.h
 * (LRC_PPHWSP_FLUSH_INVAL_SCRATCH_ADDR).
 */
#define XE_LRC_STATUS_BYTES		4096U
#define XE_LRC_SEQNO_OFFSET		512U
#define XE_LRC_SCRATCH_OFFSET		(0x34U * 4U)

/*
 * Word indices into the register state (the words after the status page)
 * of the values the driver sets: the context control, the ring's head,
 * tail, start and control, the per-context batch pointer, the context
 * timestamp (low and high), the address space ID and the page table root
 * (high, low).  From graphics 12.50 on, the ring's mode register's value is
 * at word 0x71.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_lrc_layout.h
 * (CTX_CONTEXT_CONTROL, CTX_RING_HEAD, CTX_RING_TAIL, CTX_RING_START,
 * CTX_RING_CTL, CTX_BB_PER_CTX_PTR, CTX_TIMESTAMP, CTX_TIMESTAMP_UDW,
 * CTX_ASID, CTX_PDP0_UDW, CTX_PDP0_LDW) and drivers/gpu/drm/xe/xe_lrc.c
 * (lrc_ring_mi_mode(): 0x70).
 */
#define XE_LRC_WORD_CONTROL		0x03U
#define XE_LRC_WORD_RING_HEAD		0x05U
#define XE_LRC_WORD_RING_TAIL		0x07U
#define XE_LRC_WORD_RING_START		0x09U
#define XE_LRC_WORD_RING_CONTROL	0x0bU
#define XE_LRC_WORD_BATCH_POINTER	0x13U
#define XE_LRC_WORD_TIMESTAMP		0x23U
#define XE_LRC_WORD_TIMESTAMP_HIGH	0x25U
#define XE_LRC_WORD_ADDRESS_SPACE	0x2fU
#define XE_LRC_WORD_TABLE_HIGH		0x31U
#define XE_LRC_WORD_TABLE_LOW		0x33U
#define XE_LRC_WORD_MODE		0x71U

/*
 * The context control bits a new image sets (a masked register: the bits
 * to change in 31:16): no synchronous context switch, and no restore of
 * the engine state from an image that has none yet.  The ring's mode
 * register stops the ring with bit 8, which a new image clears.  A ring's
 * control holds its size less a page, and bit 0 makes it valid; the head
 * and tail are byte offsets in bits 20:2.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/regs/xe_engine_regs.h
 * (CTX_CTRL_INHIBIT_SYN_CTX_SWITCH, CTX_CTRL_ENGINE_CTX_RESTORE_INHIBIT,
 * STOP_RING, RING_CTL_SIZE(), RING_VALID, HEAD_ADDR, TAIL_ADDR).
 */
#define XE_LRC_CONTROL_NO_SYNC_SWITCH	0x00000008U
#define XE_LRC_CONTROL_NO_RESTORE	0x00000001U
#define XE_LRC_MODE_STOP		0x00000100U
#define XE_LRC_RING_VALID		0x00000001U
#define XE_LRC_RING_OFFSET_MASK		0x001ffffcU

/*
 * A context descriptor: valid in bit 0, the legacy 64-bit addressing mode
 * (3) in bits 4:3, and bit 8 for a context that runs in its own page
 * tables; the image's GGTT address fills the bits from 12 up.
 *
 * Values referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c (LRC_VALID,
 * LRC_ADDRESSING_MODE, LRC_LEGACY_64B_CONTEXT, LRC_PRIVILEGE).
 */
#define XE_LRC_DESCRIPTOR_VALID		0x00000001U
#define XE_LRC_DESCRIPTOR_LEGACY_64	(3U << 3)
#define XE_LRC_DESCRIPTOR_PAGE_TABLES	0x00000100U

/*
 * The memory interface commands the driver writes: the type is 0 in bits
 * 31:29 and the opcode is in bits 28:23; a command of more than one word
 * holds its length less two in its low bits.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/instructions/xe_mi_commands.h (MI_NOOP,
 * MI_USER_INTERRUPT, MI_ARB_CHECK, MI_ARB_ON_OFF, MI_ARB_ENABLE,
 * MI_BATCH_BUFFER_END, MI_STORE_DATA_IMM, MI_SDI_GGTT, MI_SDI_NUM_DW(),
 * MI_LOAD_REGISTER_IMM, MI_LRI_LRM_CS_MMIO, MI_LRI_NUM_REGS(),
 * MI_LRI_FORCE_POSTED, MI_FLUSH_DW, MI_FLUSH_DW_OP_STOREDW,
 * MI_FLUSH_IMM_DW, MI_FLUSH_DW_USE_GTT, MI_BATCH_BUFFER_START) and
 * drivers/gpu/drm/xe/xe_ring_ops.c (preparser_disable(): bit 8).
 */
#define XE_MI_NOOP			0x00000000U
#define XE_MI_USER_INTERRUPT		0x01000000U
#define XE_MI_ARB_CHECK			0x02800000U
#define XE_MI_ARB_PREPARSER		0x00000100U
#define XE_MI_ARB_ON_OFF		0x04000000U
#define XE_MI_ARB_ENABLE		0x00000001U
#define XE_MI_BATCH_END			0x05000000U
#define XE_MI_STORE_DATA		0x10000000U
#define XE_MI_STORE_DATA_GGTT		0x00400000U
#define XE_MI_STORE_DATA_ONE_WORD	0x00000002U
#define XE_MI_LOAD_REGISTERS		0x11000000U
#define XE_MI_LOAD_ENGINE_RELATIVE	0x00080000U
#define XE_MI_LOAD_POSTED		0x00001000U
#define XE_MI_FLUSH			0x13000000U
#define XE_MI_FLUSH_STORE		0x00004000U
#define XE_MI_FLUSH_ONE_WORD		0x00000002U
#define XE_MI_FLUSH_GGTT_ADDRESS	0x00000004U
#define XE_MI_BATCH_START		0x18800000U
#define XE_MI_BATCH_START_WORDS		0x00000001U
#define XE_MI_BATCH_START_PAGE_TABLES	0x00000100U

/*
 * The render and compute engines' pipe control: its first word with the
 * length of six words, the bits of its first and second flag words, and
 * the bits that exist only on an engine with a 3D pipeline.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/xe/instructions/xe_gpu_commands.h (GFX_OP_PIPE_CONTROL(),
 * PIPE_CONTROL0_UNTYPED_DATAPORT_CACHE_FLUSH,
 * PIPE_CONTROL0_L3_READ_ONLY_CACHE_INVALIDATE,
 * PIPE_CONTROL0_HDC_PIPELINE_FLUSH and the PIPE_CONTROL_* bits) and
 * drivers/gpu/drm/xe/xe_ring_ops.c (PIPE_CONTROL_3D_ENGINE_FLAGS).
 */
#define XE_PIPE_CONTROL			0x7a000004U
#define XE_PIPE0_UNTYPED_FLUSH		0x00000800U
#define XE_PIPE0_L3_READ_ONLY_INVALIDATE	0x00000400U
#define XE_PIPE0_HDC_FLUSH		0x00000200U
#define XE_PIPE_COMMAND_INVALIDATE	0x20000000U
#define XE_PIPE_TILE_FLUSH		0x10000000U
#define XE_PIPE_AMFS_FLUSH		0x02000000U
#define XE_PIPE_GLOBAL_GTT		0x01000000U
#define XE_PIPE_STORE_INDEX		0x00200000U
#define XE_PIPE_CS_STALL		0x00100000U
#define XE_PIPE_SNAPSHOT_RESET		0x00080000U
#define XE_PIPE_TLB_INVALIDATE		0x00040000U
#define XE_PIPE_PSD_SYNC		0x00020000U
#define XE_PIPE_QW_WRITE		0x00004000U
#define XE_PIPE_DEPTH_STALL		0x00002000U
#define XE_PIPE_RENDER_FLUSH		0x00001000U
#define XE_PIPE_INSTRUCTION_INVALIDATE	0x00000800U
#define XE_PIPE_TEXTURE_INVALIDATE	0x00000400U
#define XE_PIPE_FLUSH_ENABLE		0x00000080U
#define XE_PIPE_DC_FLUSH		0x00000020U
#define XE_PIPE_VF_INVALIDATE		0x00000010U
#define XE_PIPE_CONSTANT_INVALIDATE	0x00000008U
#define XE_PIPE_STATE_INVALIDATE	0x00000004U
#define XE_PIPE_SCOREBOARD_STALL	0x00000002U
#define XE_PIPE_DEPTH_FLUSH		0x00000001U
#define XE_PIPE_3D_ONLY \
	(XE_PIPE_RENDER_FLUSH | XE_PIPE_DEPTH_FLUSH | XE_PIPE_TILE_FLUSH | \
	 XE_PIPE_DEPTH_STALL | XE_PIPE_SCOREBOARD_STALL | XE_PIPE_PSD_SYNC | \
	 XE_PIPE_AMFS_FLUSH | XE_PIPE_VF_INVALIDATE | XE_PIPE_SNAPSHOT_RESET)

/* The most words the commands around one job take in a ring, inline commands aside. */
#define XE_RING_JOB_WORDS_MAX		64U

/*
 * One step of the register loads that open an image: the words it leaves
 * as they are, then, when count is nonzero, one register load of count
 * registers (posted or not) at the given offsets from the engine's base,
 * each followed by the word its value takes.
 */
struct xe_lrc_step {
	uint8_t skip;
	uint8_t posted;
	uint8_t count;
	const uint16_t *registers;
};

/*
 * One 3D state command a render context's golden image is primed with, so
 * every later context starts with the command in its image: its first word
 * and its length in words; the rest of the command is zero.
 */
struct xe_lrc_state_command {
	uint32_t header;
	uint16_t words;
};

/*
 * How the contexts of one graphics IP are laid out: per hardware class the
 * size of the image (status page included) and the steps of its register
 * loads; how many bytes at the start of every image (the status page and
 * the register loads) come before the engine state proper; and the 3D
 * state commands a render golden image is primed with (none when count is
 * zero).
 */
struct xe_context_layout {
	uint32_t image_bytes[XE_HW_CLASS_COUNT];
	const struct xe_lrc_step *steps[XE_HW_CLASS_COUNT];
	unsigned step_count[XE_HW_CLASS_COUNT];
	uint32_t engine_state_offset;
	const struct xe_lrc_state_command *render_state;
	unsigned render_state_count;

	/*
	 * The register state's word indices of the context's address space
	 * ID and of the context timestamp's high half, which the driver sets
	 * when the layout has them; 0 when it has not, and the driver then
	 * leaves the word as the image has it.  Word 0 is never one of them
	 * (it is the first register load's padding).
	 * Xe2: XE_LRC_WORD_ADDRESS_SPACE (0x2f, register 0x278) and
	 * XE_LRC_WORD_TIMESTAMP_HIGH (0x25, register 0x3ac).
	 * Graphics 12.70 to 12.74: 0 and 0.  Their images hold other
	 * registers at those words (0x278 at 0x2f, 0x28c at 0x25: the context's
	 * page directory pointers), and the IPs have neither an address space
	 * ID nor a 64-bit context timestamp.
	 *
	 * Values referenced: Linux 7.2 drivers/gpu/drm/xe/xe_lrc.c lines 484 to
	 * 530 (mtl_rcs_offsets[]), lines 238 to 300 (gen12_xcs_offsets[],
	 * dg2_xcs_offsets[]), lines 549 and 554 (XE2_CTX_COMMON: 0x3ac at word
	 * 0x24, 0x278 at word 0x2e, each the load's offset before its value)
	 * and lines 1572 to 1590 (the timestamp's high half only with
	 * has_64bit_timestamp, the address space ID only with has_asid), and
	 * drivers/gpu/drm/xe/xe_pci.c lines 101 to 111 (XE2_GFX_FEATURES: both,
	 * which graphics_xelpg at lines 91 to 99 lacks).
	 */
	unsigned address_space_word;
	unsigned timestamp_high_word;
};

/*
 * What one job writes into a ring around its work: the hardware class of
 * the engine, the work (inline commands copied into the ring, and a batch
 * to start, in the context's page tables or the GGTT, when batch_address
 * is nonzero), the GGTT address and value of the seqno the job writes
 * when it is done, and, for a render or compute engine, whether its flush
 * names the untyped data port cache (graphics 20 on; zero when the graphics
 * description's no_untyped_flush is set).
 *
 * depth_flush_first, for a render or compute engine, puts a pipe control
 * that flushes only the depth cache before the closing flush: its flags are
 * XE_PIPE_DEPTH_FLUSH alone (the compute engine keeps it, as the hardware
 * workaround asks for both classes), no first flags, the status page's
 * scratch word (XE_LRC_SCRATCH_OFFSET) as its address and 0 as its value;
 * no post-sync write is asked, since no write flag is set.  It adds the
 * six words of one pipe control.  It is
 * nonzero when the graphics description's render_flush_depth_first is set
 * (graphics 12.70 to 12.74), and ignored for the other classes.
 *
 * Procedure referenced: Linux 7.2 drivers/gpu/drm/xe/xe_ring_ops.c lines
 * 211 to 220 (emit_render_cache_flush(): the depth flush before the
 * flags, for every class that reaches it) and
 * drivers/gpu/drm/xe/xe_wa_oob.rules lines 40 and 41 (14016712196).
 */
struct xe_ring_job {
	unsigned hw_class;
	const uint32_t *inline_words;
	unsigned inline_count;
	uint64_t batch_address;
	unsigned batch_in_page_tables;
	uint32_t seqno_address;
	uint32_t seqno;
	unsigned untyped_flush;
	unsigned depth_flush_first;
};

/*
 * Writes a new context image's register loads for an engine at mmio_base:
 * the load commands with their offsets, the context control, the mode with
 * the ring not stopped, and the end of the loads.  The image (words, at
 * least the class's image size) is zeroed first.  Returns 0, EINVAL for a
 * class the layout has no image for, or E2BIG when the loads do not fit.
 */
int
drv_xe_lrc_build_default(
	const struct xe_context_layout *layout,
	unsigned hw_class,
	uint32_t mmio_base,
	uint32_t *image,
	size_t words);

/*
 * Sets a context image's ring: its GGTT address, size (a power of two of
 * at least a page), head and tail, and zeroes the context timestamp.  The
 * timestamp's high half, at the layout's timestamp_high_word, is zeroed
 * too when the layout has that word; a layout without it (0) leaves the
 * image's word as it is.
 */
void
drv_xe_lrc_set_ring(
	const struct xe_context_layout *layout,
	uint32_t *image,
	uint32_t ring_address,
	uint32_t ring_bytes,
	uint32_t head,
	uint32_t tail);

/*
 * Sets a context image's ring tail, the byte offset where the engine stops.
 */
void
drv_xe_lrc_set_tail(
	uint32_t *image,
	uint32_t tail);

/*
 * Reads a context image's ring head, the byte offset the engine reached.
 */
uint32_t
drv_xe_lrc_head(
	const uint32_t *image);

/*
 * Sets the root of the page tables a context runs in, and the address
 * space ID at the layout's address_space_word when the layout has that
 * word.  A layout without it (0) leaves the image's word as it is, and
 * address_space is not used.
 */
void
drv_xe_lrc_set_page_tables(
	const struct xe_context_layout *layout,
	uint32_t *image,
	uint64_t root,
	uint32_t address_space);

/*
 * Builds a context's descriptor from its image's GGTT address (page
 * aligned) and whether it runs in page tables of its own.
 */
uint64_t
drv_xe_lrc_descriptor(
	uint32_t image_address,
	unsigned page_tables);

/*
 * Writes a register load of up to 62 registers into words: the command,
 * then each offset (absolute, not engine relative) and value.  Returns the
 * number of words written, or 0 when there is no register or no room.
 */
unsigned
drv_xe_ring_load_registers(
	const uint32_t *offsets,
	const uint32_t *values,
	unsigned count,
	uint32_t *words,
	unsigned capacity);

/*
 * Writes a render golden image's 3D state commands into words.  Returns
 * the number of words written, or 0 when they do not fit.
 */
unsigned
drv_xe_ring_render_state(
	const struct xe_context_layout *layout,
	uint32_t *words,
	unsigned capacity);

/*
 * Writes the commands of one job into words: invalidations, the inline
 * commands, the batch start, the flush and seqno write, and the user
 * interrupt, padded to an even number of words.  Returns the number of
 * words, or 0 when they do not fit or the class takes no jobs.
 */
unsigned
drv_xe_ring_job(
	const struct xe_ring_job *job,
	uint32_t *words,
	unsigned capacity);

/*
 * Copies words into a ring of ring_bytes (a power of two) at tail (bytes),
 * wrapping at its end.  Returns the new tail.
 */
uint32_t
drv_xe_ring_copy(
	uint32_t *ring,
	uint32_t ring_bytes,
	uint32_t tail,
	const uint32_t *words,
	unsigned count);

/*
 * Reports whether a seqno has been reached by the last one written,
 * allowing for the 32-bit count to wrap.
 */
int
drv_xe_seqno_passed(
	uint32_t written,
	uint32_t seqno);

#endif
