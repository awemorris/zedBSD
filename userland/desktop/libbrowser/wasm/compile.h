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

int wasm_function_compile(const struct wasm_module *module, uint32_t function, const uint32_t *type_ids, struct vm_code *model);
void wasm_compiled_free(struct vm_code *model);
uint64_t wasm_signature_shape(const struct wasm_module *module, uint32_t type);

#endif
