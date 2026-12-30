/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Validating the functions of a module.
 */

#include "wasm/validate.h"

#include <errno.h>

/*
 * Validates one function.
 */
int
wasm_function_check(
	const struct wasm_module *module,
	uint32_t function,
	const uint8_t *declared,
	struct wasm_error *error)
{
	(void)module;
	(void)function;
	(void)declared;
	error->offset = 0U;
	error->text[0] = '\0';

	/* Nothing is checked yet. */
	return EINVAL;
}

/*
 * Validates every function, constant expression and segment of a module.
 */
int
wasm_module_check(
	const struct wasm_module *module,
	struct wasm_error *error)
{
	(void)module;
	error->offset = 0U;
	error->text[0] = '\0';

	/* Nothing is checked yet. */
	return EINVAL;
}
