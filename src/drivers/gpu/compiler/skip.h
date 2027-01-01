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
 * Decides which skippable regions a thread may jump over when none of its
 * channels is in the region's predicate.
 *
 * Input: `ir` not NULL; `ok` has room for ir->instruction_count entries.
 *
 * Output: ok[i] is 1 when instruction i is the SKIP_BEGIN of a region that
 * may be jumped over, 0 for every other instruction.  A region that could
 * not be proven (or a shader too long to check, or no memory for the check)
 * gets 0: it runs for every thread, which is always correct.
 *
 * The backend's side of the promise: the region is left out only by a
 * thread none of whose running channels is in the predicate, and a thread
 * that enters it runs it on all of its running channels.
 */
void drv_gpu_ir_skip_regions(const struct drv_gpu_shader_ir *ir, uint32_t *ok);

#endif
