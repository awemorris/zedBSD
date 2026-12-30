/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a module into its structure.
 */

#include "wasm/module.h"

#include <errno.h>

/*
 * Reads a module from its bytes.
 */
int
wasm_module_read(
	const uint8_t *bytes,
	size_t size,
	struct wasm_module **module,
	struct wasm_error *error)
{
	(void)bytes;
	(void)size;
	(void)module;
	error->offset = 0U;
	error->text[0] = '\0';

	/* Nothing is read yet. */
	return EINVAL;
}

/*
 * Frees a module and everything it holds.
 */
void
wasm_module_free(
	struct wasm_module *module)
{
	(void)module;
}
