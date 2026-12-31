/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The libFuzzer target of the translation
 * (tests/browser-wgsl-emit-host-test.sh --fuzz): a source that reads, checks
 * and validates has every entry point translated, the vertex shaders also
 * drawing points.  The translation must answer 0, EINVAL, ENOTSUP or ENOMEM,
 * and each module it gives must be valid SPIR-V for Vulkan 1.0 with every
 * index into memory held below a bound.
 */

#include "browser-wgsl-emit-chain.h"

#include "wgsl/emit.h"

#include <spirv-tools/libspirv.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void fuzz_entry(const struct wgsl_validated *validated, const struct wgsl_entry *entry, uint32_t flags);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

/*
 * Translates every entry point of one source.
 */
int
LLVMFuzzerTestOneInput(
	const uint8_t *data,
	size_t size)
{
	const struct wgsl_entry *entries;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_error error;
	size_t index;
	int status;

	/* The three steps before the translation. */
	module = NULL;
	checked = NULL;
	validated = NULL;
	status = wgsl_module_read((const char *)data, size, &module, &error);
	if (status == 0)
		status = wgsl_module_check(module, &checked, &error);
	if (status == 0)
		status = wgsl_module_validate(checked, &validated, &error);

	/* Every entry point, and a vertex one once more with points. */
	if (status == 0) {
		entries = (const struct wgsl_entry *)validated->entries.items;
		for (index = 0U; index < validated->entries.count; index++) {
			fuzz_entry(validated, &entries[index], 0U);
			if (entries[index].shader == WGSL_SHADER_VERTEX)
				fuzz_entry(validated, &entries[index], WGSL_EMIT_POINTS);
		}
	}
	wgsl_validated_free(validated);
	wgsl_checked_free(checked);
	wgsl_module_free(module);

	/* Succeeded: nothing went wrong. */
	return 0;
}

/* Translates one entry point and checks what came of it. */
static void
fuzz_entry(
	const struct wgsl_validated *validated,
	const struct wgsl_entry *entry,
	uint32_t flags)
{
	struct wb_vector bindings;
	struct wgsl_emit_request request;
	struct wgsl_emitted emitted;
	spv_context context;
	spv_diagnostic diagnostic;
	spv_result_t result;
	const char *why;
	int status;

	/* Each resource and each pair of a texture and a sampler at its own place. */
	wb_vector_init(&bindings, sizeof(struct wgsl_binding));
	status = wgsl_emit_bindings(validated, entry, &bindings);
	if (status != 0) {
		wb_vector_release(&bindings);
		return;
	}

	/* The translation. */
	memset(&request, 0, sizeof(request));
	request.validated = validated;
	request.entry = entry;
	request.bindings = (const struct wgsl_binding *)bindings.items;
	request.binding_count = (uint32_t)bindings.count;
	request.flags = flags;
	why = NULL;
	status = wgsl_emit(&request, &emitted, &why);
	wb_vector_release(&bindings);
	if (status != 0 && status != EINVAL && status != ENOTSUP && status != ENOMEM)
		abort();
	if (status != 0)
		return;

	/* The module must be valid. */
	context = spvContextCreate(SPV_ENV_VULKAN_1_0);
	diagnostic = NULL;
	result = spvValidateBinary(context, emitted.words, emitted.count, &diagnostic);
	if (result != SPV_SUCCESS) {
		if (diagnostic != NULL)
			fprintf(stderr, "invalid module: %s\n", diagnostic->error);
		abort();
	}
	spvDiagnosticDestroy(diagnostic);
	spvContextDestroy(context);

	/* No index may leave the memory. */
	why = emit_chain_check(emitted.words, emitted.count);
	if (why != NULL) {
		fprintf(stderr, "unheld index: %s\n", why);
		abort();
	}
	wgsl_emitted_release(&emitted);
}
