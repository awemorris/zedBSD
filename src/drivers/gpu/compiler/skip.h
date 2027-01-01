/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the values of the scalar shader IR are read and made by, and which
 * blocks of it a thread may jump over.
 *
 * The parser turns a branch into selections: both sides run on every
 * channel, and the marks SKIP_BEGIN and SKIP_END say where a side starts
 * and ends and which channels want it.  A backend that has a jump asks here
 * which of the marked regions a thread none of whose channels wants may
 * leave out.  Nothing here knows a target.
 */

#ifndef DRIVERS_GPU_COMPILER_SKIP_H
#define DRIVERS_GPU_COMPILER_SKIP_H

#include "ir.h"

#include <stdint.h>

/*
 * The values an instruction reads and makes.
 *
 * drv_gpu_ir_operands() counts the values its operation reads;
 * drv_gpu_ir_sources() counts the guard of a guarded texture message after
 * them as well.  drv_gpu_ir_source() names the index-th of the sources, and
 * drv_gpu_ir_results() counts the consecutive values made from `dst`.
 *
 * Input: `inst` not NULL; `index` below drv_gpu_ir_sources(inst).  The value
 * named may be outside the IR when the IR is inconsistent: the caller
 * compares it with value_count.
 */
uint32_t drv_gpu_ir_operands(const struct drv_gpu_shader_ir_inst *inst);
uint32_t drv_gpu_ir_sources(const struct drv_gpu_shader_ir_inst *inst);
uint32_t drv_gpu_ir_source(const struct drv_gpu_shader_ir_inst *inst, uint32_t index);
uint32_t drv_gpu_ir_results(const struct drv_gpu_shader_ir_inst *inst);

/*
 * What a backend asks for beside the proof that no garbage is seen.
 *
 * CLEAN_LOADS: no garbage is the offset of a load of a storage buffer or of
 * the shared memory, even one whose word nothing sees; for a target whose
 * load at a wrong address faults.  CLEAN_QUADS: no garbage is the operand
 * of a derivative, or of a texture message that chooses its level by one,
 * on any pixel of a quad that sees the result.
 */
#define DRV_GPU_IR_SKIP_CLEAN_LOADS	1U
#define DRV_GPU_IR_SKIP_CLEAN_QUADS	2U

/*
 * What a backend can do to skip more.
 *
 * SHORT_END: it closes a region where `ok` says, which may be before its
 * SKIP_END.  LOOP_MASKS: it lets the check use that the channels still in a
 * loop are among the ones that entered it.  CONSTANTS_FIRST: it makes the
 * constants of a region `ok` marks before its jump.
 */
#define DRV_GPU_IR_SKIP_SHORT_END	4U
#define DRV_GPU_IR_SKIP_LOOP_MASKS	8U
#define DRV_GPU_IR_SKIP_CONSTANTS_FIRST	16U

/*
 * Decides which skippable regions a thread may jump over when none of its
 * channels is in the region's predicate.
 *
 * Input: `ir` not NULL; `flags` is zero or any of DRV_GPU_IR_SKIP_*; `ok` has room for ir->instruction_count entries.
 *
 * Output: when instruction i is the SKIP_BEGIN of a region that may be
 * jumped over, ok[i] is the index of the first instruction after it that
 * every thread runs: the region's SKIP_END, or earlier with SHORT_END.
 * With CONSTANTS_FIRST, ok[i] is 1 when instruction i is a constant inside
 * such a region that is read after it.  ok[i] is 0 for every other
 * instruction.  The regions that may be jumped over never nest: one that
 * holds another SKIP_BEGIN gets 0.  A region that could
 * not be proven (or a shader too long to check, or no memory for the check)
 * gets 0: it runs for every thread, which is always correct.
 *
 * The backend's side of the promise: the region is left out only by a
 * thread none of whose running channels is in the predicate, and a thread
 * that enters it runs it on all of its running channels.
 */
void drv_gpu_ir_skip_regions(const struct drv_gpu_shader_ir *ir, uint32_t flags, uint32_t *ok);

#endif
