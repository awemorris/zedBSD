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
 * drawing points.  Each override gets a value picked from the source's bytes,
 * or none.  The translation must answer 0, EINVAL, ENOTSUP or ENOMEM,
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

/* The most bindings and override values a translation is given. */
#define FUZZ_BINDINGS		32U
#define FUZZ_SETTINGS		32U

static void fuzz_entry(const struct wgsl_validated *validated, const struct wgsl_entry *entry, uint32_t flags, unsigned seed);
static uint32_t fuzz_settings(const struct wgsl_validated *validated, unsigned seed, struct wgsl_setting *settings);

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
	unsigned seed;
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

	/* The values of the overrides are picked from the source's bytes. */
	seed = (unsigned)size;
	for (index = 0U; index < size; index++)
		seed = seed * 31U + data[index];

	/* Every entry point, and a vertex one once more with points. */
	if (status == 0) {
		entries = (const struct wgsl_entry *)validated->entries.items;
		for (index = 0U; index < validated->entries.count; index++) {
			fuzz_entry(validated, &entries[index], 0U, seed);
			if (entries[index].shader == WGSL_SHADER_VERTEX)
				fuzz_entry(validated, &entries[index], WGSL_EMIT_POINTS, seed);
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
	uint32_t flags,
	unsigned seed)
{
	const struct wgsl_resource *resources;
	struct wgsl_binding bindings[FUZZ_BINDINGS];
	struct wgsl_setting settings[FUZZ_SETTINGS];
	struct wgsl_emit_request request;
	struct wgsl_emitted emitted;
	spv_context context;
	spv_diagnostic diagnostic;
	spv_result_t result;
	const char *why;
	size_t count;
	size_t index;
	int status;

	/* Each resource at the place its attributes give. */
	resources = (const struct wgsl_resource *)validated->resources.items;
	count = validated->resources.count;
	if (count > FUZZ_BINDINGS)
		count = FUZZ_BINDINGS;
	for (index = 0U; index < count; index++) {
		bindings[index].variable = resources[index].variable;
		bindings[index].sampler = 0U;
		bindings[index].set = resources[index].group;
		bindings[index].binding = resources[index].binding;
	}

	/* The translation. */
	memset(&request, 0, sizeof(request));
	request.validated = validated;
	request.entry = entry;
	request.bindings = bindings;
	request.binding_count = (uint32_t)count;
	request.flags = flags;
	request.settings = settings;
	request.setting_count = fuzz_settings(validated, seed, settings);
	why = NULL;
	status = wgsl_emit(&request, &emitted, &why);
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

/* A value for some of the module's overrides, from the values that are edges of the types. */
static uint32_t
fuzz_settings(
	const struct wgsl_validated *validated,
	unsigned seed,
	struct wgsl_setting *settings)
{
	static const double values[] = {
		0.0, 1.0, 2.0, 3.0, 4.0, 8.0, 31.0, 32.0, -1.0, -2.0, 0.5, 100.0,
		65504.0, 65536.0, 2147483647.0, 2147483648.0, -2147483648.0, 4294967295.0, 4294967296.0, 3.5e38
	};
	const struct wgsl_module *module;
	uint32_t node;
	uint32_t count;
	unsigned pick;

	/* Some overrides keep their own values. */
	module = validated->checked->module;
	count = 0U;
	for (node = module->nodes[module->root].b; node != 0U && count < FUZZ_SETTINGS; node = module->nodes[node].next) {
		if (module->nodes[node].kind != WGSL_NODE_OVERRIDE)
			continue;
		seed = seed * 1103515245U + 12345U;
		pick = (seed >> 16) % (unsigned)(sizeof(values) / sizeof(values[0]) + 4U);
		if (pick >= sizeof(values) / sizeof(values[0]))
			continue;
		settings[count].override = node;
		settings[count].value = values[pick];
		count++;
	}

	/* Succeeded: how many were set. */
	return count;
}
