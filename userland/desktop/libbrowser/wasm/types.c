/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* The process's numbers of function types: not made yet. */

#include "wasm/store.h"

#include <errno.h>

int
wasm_type_number(
	const uint8_t *types,
	uint32_t parameters,
	uint32_t results,
	uint32_t *number)
{
	(void)types;
	(void)parameters;
	(void)results;
	*number = 0U;
	return ENOSYS;
}
