/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebAssembly object of scripts: its names, the Module class and
 * WebAssembly.validate.  api.c makes the object at the first read of its name
 * and throws its errors; api-module.c is the Module class and the reading of
 * a module a script gives.
 *
 * The object is hidden unless the environment variable BROWSER_WASM is 1.
 */

#ifndef KEILAND_BROWSER_WASM_API_H
#define KEILAND_BROWSER_WASM_API_H

#include "wasm/instance.h"

/* The most bytes a module of a script's may have: its reading and checking stop the page for that long. */
#define WASM_API_MAX_BYTES	(64U * 1024U * 1024U)

/* Tells whether the environment asks for the WebAssembly object (BROWSER_WASM=1); read once, any thread (api.c). */
int wasm_api_wanted(void);

/* Makes the WebAssembly object of a realm, for the first read of its name: 0, or an errno value (api.c). */
int wasm_api_make(struct vm_realm *realm, vm_value *value);

/* Puts Module on the namespace object, a slot the collector knows: 0, or an errno value (api-module.c). */
int wasm_api_install_module(struct vm_realm *realm, const vm_value *space);

/* WebAssembly.validate (api-module.c). */
int wasm_api_validate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * Reads and checks the module in the bytes of source, a value a script gave.
 * who heads the messages ("WebAssembly.Module()").  0 with a use of the
 * module, VM_THROWN, or an errno value.  It runs no script (api-module.c).
 */
int wasm_api_compile(struct vm_realm *realm, const char *who, vm_value source, struct wasm_shared_module **shared);

/* Makes a Module object of a prototype, which takes the use of shared on success: 0, or an errno value (api-module.c). */
int wasm_api_module_new(struct vm_realm *realm, struct wasm_shared_module *shared, struct vm_object *prototype, vm_value *result);

/* Reports the module of a Module object, or NULL (api-module.c). */
struct wasm_shared_module *wasm_api_module_of(vm_value value);

/* Throws an error of a kind of the engine's (enum vm_error_kind) with "<who>: <text>": VM_THROWN or ENOMEM (api.c). */
int wasm_api_throw(struct vm_realm *realm, int kind, const char *who, const char *text);

#endif
