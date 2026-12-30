/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turning a validated function of a module into the code unit of raw numbers
 * that the virtual machine runs (wasm/compile.h).
 */

#include "wasm/compile.h"
#include "wasm/validate.h"
#include "vm/raw.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * Turns a function the module defines, which wasm_module_check has passed,
 * into a model of a code unit of raw numbers.
 */
int
wasm_function_compile(
	const struct wasm_module *module,
	uint32_t function,
	const uint32_t *type_ids,
	struct vm_code *model)
{
	/* Nothing is turned into code yet. */
	memset(model, 0, sizeof(*model));
	if (function >= module->function_count || type_ids == NULL)
		return EINVAL;

	/* Reports that the instructions are not supported. */
	return ENOTSUP;
}

/*
 * Frees the words of a model that wasm_function_compile made.
 */
void
wasm_compiled_free(
	struct vm_code *model)
{
	/* The words are the only allocation of a model. */
	free(model->words);
	model->words = NULL;
	model->word_count = 0U;
}

/*
 * Tells what a call of a function type takes and gives (VM_RAW_SHAPE).
 */
uint64_t
wasm_signature_shape(
	const struct wasm_module *module,
	uint32_t type)
{
	const struct wasm_signature *signature;
	uint32_t numbers;
	uint32_t number_results;
	uint32_t references;
	uint32_t reference_results;
	uint32_t index;
	uint8_t value;

	/* Counts the parameters and then the results by their kinds. */
	signature = &module->types[type];
	numbers = 0U;
	number_results = 0U;
	references = 0U;
	reference_results = 0U;
	for (index = 0U; index < signature->parameters + signature->results; index++) {
		value = module->value_types[signature->first + index];
		if (value == WASM_TYPE_FUNCREF || value == WASM_TYPE_EXTERNREF) {
			if (index < signature->parameters) {
				references++;
			} else {
				reference_results++;
			}
		} else {
			if (index < signature->parameters) {
				numbers++;
			} else {
				number_results++;
			}
		}
	}

	/* Succeeded: the shape of the type. */
	return VM_RAW_SHAPE(numbers, number_results, references, reference_results);
}
