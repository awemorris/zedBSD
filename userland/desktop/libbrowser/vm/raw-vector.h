/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vector instructions of WebAssembly's code units (the operations from
 * VM_RAW_VECTOR_FIRST up to VM_RAW_HOST_FIRST), run by a loop of their own:
 * cases in the loop of raw.c would slow the units that have none.
 */

#ifndef KEILAND_BROWSER_VM_RAW_VECTOR_H
#define KEILAND_BROWSER_VM_RAW_VECTOR_H

#include <stdint.h>

/*
 * Runs the vector instruction at pc and the vector instructions that follow it
 * (only the first with one set), and returns the pc of the first instruction
 * that is none.  *trapped is 1 when the instruction at the pc returned reaches
 * past the memory, and nothing of it was written.
 */
uint32_t vm_raw_vector_run(const uint32_t *words, uint32_t pc, uint64_t *registers, uint64_t *const *globals,
    unsigned char *memory, uint64_t memory_bytes, int one, int *trapped);

#endif
