/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turning a validated function of a module into the code unit of raw numbers
 * (vm/raw.h) that the virtual machine runs.
 *
 * A function is turned into code when it is first called.  Nothing here knows
 * about the heap, a realm or JavaScript.
 */

#ifndef KEILAND_BROWSER_WASM_COMPILE_H
#define KEILAND_BROWSER_WASM_COMPILE_H

#include "vm/bytecode.h"
#include "wasm/module.h"

#include <stdint.h>

/* The most words the code of one function has. */
#define WASM_COMPILE_MAX_WORDS	(1U << 24)

/*
 * Turns a function the module defines, which wasm_module_check has passed,
 * into a model of a code unit of raw numbers: its words (allocated, freed by
 * wasm_compiled_free), its registers, its shape and its type.  type_ids has
 * the number of each function type of the module in the process.
 *
 * Returns 0; E2BIG for a function that needs more registers or words than a
 * code unit has; ENOMEM; ENOTSUP for an instruction not translated yet;
 * EINVAL for a body that was not checked.
 */
int wasm_function_compile(const struct wasm_module *module, uint32_t function, const uint32_t *type_ids, struct vm_code *model);

/* Makes the unit of a function type that calls the host's function of number host and returns what it gave. */
int wasm_host_call_compile(uint64_t shape, uint32_t type_id, uint32_t host, struct vm_code *model);
void wasm_compiled_free(struct vm_code *model);

/* What a call of a function type takes and gives (VM_RAW_SHAPE). */
uint64_t wasm_signature_shape(const struct wasm_module *module, uint32_t type);

#endif
