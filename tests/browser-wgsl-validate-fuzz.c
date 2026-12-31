/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Feeds one source to the reading, checking and validation of a WGSL module
 * and checks what comes out: an accepted module's statements and functions can
 * each end some way, its entry points are functions, a refusal has a text and
 * a place inside the source, and the words of every diagnostic control are read
 * or refused.  It serves libFuzzer and the mutation runs of the validation host
 * test.
 */

#include "wgsl/validate-internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How the runs ended: not read, refused by the check, refused by the validation, accepted. */
long wgsl_validate_fuzz_unparsed;
long wgsl_validate_fuzz_unchecked;
long wgsl_validate_fuzz_refused;
long wgsl_validate_fuzz_accepted;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
int validate_uniform_step(const struct wgsl_checked *checked, struct wgsl_validated *validated, struct wgsl_error *error);
static void fuzz_require(int condition, const char *what);
static void fuzz_error(size_t length, const struct wgsl_error *error);
static void fuzz_validated(const struct wgsl_validated *validated);
static void fuzz_uniform(const struct wgsl_checked *checked, struct wgsl_validated *validated);
static void fuzz_control(const struct wgsl_checked *checked);

int
LLVMFuzzerTestOneInput(
	const uint8_t *data,
	size_t size)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_error error;
	int status;

	/* A source that is not a module at all ends here. */
	module = NULL;
	status = wgsl_module_read((const char *)data, size, &module, &error);
	if (status != 0) {
		wgsl_validate_fuzz_unparsed++;
		return 0;
	}

	/* So does one the check refuses. */
	checked = NULL;
	status = wgsl_module_check(module, &checked, &error);
	if (status != 0) {
		wgsl_validate_fuzz_unchecked++;
		wgsl_module_free(module);
		return 0;
	}

	/* The validation takes it or refuses it at a place. */
	validated = NULL;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_validate(checked, &validated, &error);
	if (status == EINVAL) {
		fuzz_require(validated == NULL, "a refusal gives nothing");
		fuzz_error(module->length, &error);
		wgsl_validate_fuzz_refused++;
	} else if (status == 0) {
		fuzz_validated(validated);
		fuzz_uniform(checked, validated);
		wgsl_validate_fuzz_accepted++;
		wgsl_validated_free(validated);
	}
	fuzz_control(checked);

	wgsl_checked_free(checked);
	wgsl_module_free(module);

	/* Succeeded: the source was taken. */
	return 0;
}

/* Stops the run at a property that does not hold. */
static void
fuzz_require(
	int condition,
	const char *what)
{
	if (condition != 0)
		return;

	fprintf(stderr, "a property does not hold: %s\n", what);
	abort();
}

/* A refusal has a text and lies inside the source. */
static void
fuzz_error(
	size_t length,
	const struct wgsl_error *error)
{
	fuzz_require(error->text[0] != '\0', "a refusal has a text");
	fuzz_require((size_t)error->offset + error->length <= length, "a refusal lies in the source");
}

/* Every statement and function of an accepted module can end some way. */
static void
fuzz_validated(
	const struct wgsl_validated *validated)
{
	const struct wgsl_module *module;
	const struct wgsl_entry *entry;
	uint32_t node;
	uint32_t kind;
	size_t index;

	module = validated->checked->module;
	for (node = 1U; node < module->node_count; node++) {
		kind = module->nodes[node].kind;
		if (kind == WGSL_NODE_FUNCTION) {
			fuzz_require(validated->flows[node] != 0U, "a function ends some way");
			fuzz_require(validated->flows[module->nodes[node].c] != 0U, "a body ends some way");
		}
		if (kind >= WGSL_NODE_BLOCK && kind <= WGSL_NODE_CALL_STATEMENT && kind != WGSL_NODE_DEFAULT)
			fuzz_require(validated->flows[node] != 0U, "a statement ends some way");
	}

	/* The entry points are functions. */
	for (index = 0; index < validated->entries.count; index++) {
		entry = wb_vector_at(&validated->entries, index);
		fuzz_require(module->nodes[entry->function].kind == WGSL_NODE_FUNCTION, "an entry point is a function");
		fuzz_require(entry->shader < WGSL_SHADER_COUNT, "an entry point has a stage");
	}
}

/* The uniformity analysis of an accepted module ends in one of its three ways. */
static void
fuzz_uniform(
	const struct wgsl_checked *checked,
	struct wgsl_validated *validated)
{
	struct wgsl_error error;
	int status;

	memset(&error, 0, sizeof(error));
	status = validate_uniform_step(checked, validated, &error);
	fuzz_require(status == 0 || status == EINVAL || status == ENOMEM, "the analysis ends one of three ways");
	if (status == EINVAL)
		fuzz_error(checked->module->length, &error);
}

/* The words of every diagnostic control are read or refused, and noted. */
static void
fuzz_control(
	const struct wgsl_checked *checked)
{
	const struct wgsl_module *module;
	const struct wgsl_node *nodes;
	struct wgsl_validated validated;
	struct wgsl_validator validator;
	struct wgsl_error error;
	enum wgsl_severity severity;
	enum wgsl_rule rule;
	uint32_t severity_word;
	uint32_t rule_word;
	uint32_t node;
	int status;

	/* A validator of its own, with only the list of notices. */
	module = checked->module;
	nodes = module->nodes;
	memset(&validated, 0, sizeof(validated));
	wb_vector_init(&validated.notices, sizeof(struct wgsl_notice));
	memset(&validator, 0, sizeof(validator));
	validator.checked = checked;
	validator.module = module;
	validator.validated = &validated;
	validator.error = &error;

	/* The directives and the attributes, which hold the two words. */
	for (node = 1U; node < module->node_count; node++) {
		if (nodes[node].kind == WGSL_NODE_DIAGNOSTIC) {
			severity_word = nodes[node].a;
			rule_word = nodes[node].b;
		} else if (nodes[node].kind == WGSL_NODE_ATTRIBUTE && nodes[node].detail == WGSL_ATTRIBUTE_DIAGNOSTIC) {
			severity_word = nodes[node].a;
			rule_word = nodes[severity_word].next;
		} else {
			continue;
		}
		memset(&error, 0, sizeof(error));
		status = wgsl_validate_control(&validator, severity_word, rule_word, &severity, &rule);
		if (status == EINVAL) {
			fuzz_error(module->length, &error);
			continue;
		}
		fuzz_require(severity != WGSL_SEVERITY_NONE, "a control names a severity");
		status = wgsl_validate_note(&validator, node, severity, rule, "noted");
		fuzz_require(status == 0, "a note is kept");
	}
	fuzz_require(validated.notices.count <= 12U, "one notice of each severity and rule");
	wb_vector_release(&validated.notices);
}
