/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Validating a checked WGSL module: making and freeing the result, running the
 * steps one after another, and what the steps share — refusing at a place,
 * counting the work a module asks for, noting warnings and reading the words of
 * a diagnostic control.
 */

#include "wgsl/validate-internal.h"
#include "wgsl/internal.h"
#include "wgsl/uniform.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The texts of the refusals. */
#define VALIDATE_TOO_LARGE	"the module is too large to check"
#define VALIDATE_NO_SEVERITY	"a severity must be error, warning, info or off"

/* A severity and the word that names it. */
struct validate_severity {
	const char *word;
	enum wgsl_severity severity;
};

/*
 * The steps of the validation, in the order they are run.  Each one may rely
 * on what those before it let through.
 */
static int (*const validate_steps[])(struct wgsl_validator *) = {
	wgsl_flow_validate,
	wgsl_attributes_validate,
	wgsl_entries_validate,
	wgsl_uses_validate,
	wgsl_memory_validate,
	wgsl_handles_validate,
	wgsl_uniform_validate
};

/* The words that name the severities a diagnostic control may give. */
static const struct validate_severity validate_severities[] = {
	{ "error", WGSL_SEVERITY_ERROR },
	{ "warning", WGSL_SEVERITY_WARNING },
	{ "info", WGSL_SEVERITY_INFO },
	{ "off", WGSL_SEVERITY_OFF }
};

static void validate_vectors(struct wgsl_validated *validated);
static int validate_word_is(const struct wgsl_module *module, uint32_t word, const char *text);

/*
 * Validates a module whose declarations have been checked.
 *
 * Gives 0 and what was found, to be freed with wgsl_validated_free, which
 * needs the checking and its module to live as long; EINVAL with the place and
 * the text of the first thing that is wrong in *error; or ENOMEM.  On a
 * failure *validated is left alone.
 */
int
wgsl_module_validate(
	const struct wgsl_checked *checked,
	struct wgsl_validated **validated,
	struct wgsl_error *error)
{
	struct wgsl_validator validator;
	struct wgsl_validated *made;
	size_t step;
	int status;

	/* Makes the result, whose arrays the steps fill in. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->checked = checked;
	validate_vectors(made);

	/* One set of ways to end for each node. */
	made->flows = calloc(checked->module->node_count, sizeof(*made->flows));
	if (made->flows == NULL) {
		wgsl_validated_free(made);
		return ENOMEM;
	}

	/* The steps work on one run. */
	memset(&validator, 0, sizeof(validator));
	validator.checked = checked;
	validator.module = checked->module;
	validator.validated = made;
	validator.error = error;

	/* Runs each step, stopping at the first that refuses. */
	for (step = 0; step < sizeof(validate_steps) / sizeof(validate_steps[0]); step++) {
		status = validate_steps[step](&validator);
		if (status != 0) {
			free(validator.parameter_uses);
			wgsl_validated_free(made);
			return status;
		}
	}
	free(validator.parameter_uses);
	*validated = made;

	/* Succeeded: the caller owns the result. */
	return 0;
}

/*
 * Frees what the validation of a module found; NULL is nothing.  The checking
 * and the module are not freed.
 */
void
wgsl_validated_free(
	struct wgsl_validated *validated)
{
	/* Nothing was found out. */
	if (validated == NULL)
		return;

	/* The arrays by node and by declaration go. */
	free(validated->flows);
	free(validated->positions);
	free(validated->use_runs);
	free(validated->roots);
	free(validated->wholes);
	free(validated->pair_runs);

	/* So do the lists. */
	wb_vector_release(&validated->entries);
	wb_vector_release(&validated->notices);
	wb_vector_release(&validated->resources);
	wb_vector_release(&validated->overrides);
	wb_vector_release(&validated->io);
	wb_vector_release(&validated->uses);
	wb_vector_release(&validated->writes);
	wb_vector_release(&validated->pairs);
	free(validated);
}

/*
 * Records a refusal about the bytes a node covers.  Gives EINVAL.
 */
int
wgsl_validate_refuse(
	struct wgsl_validator *validator,
	uint32_t node,
	const char *text)
{
	/* The place is the node's. */
	wgsl_module_error(validator->module, node, text, validator->error);

	/* The module is not one that may be. */
	return EINVAL;
}

/*
 * Records a refusal about the bytes of one token.  Gives EINVAL.
 */
int
wgsl_validate_refuse_token(
	struct wgsl_validator *validator,
	uint32_t token,
	const char *text)
{
	const struct wgsl_token *found;

	/* The place is the token's. */
	found = &validator->module->tokens[token];
	wgsl_error_set(validator->error, found->offset, found->length, text);

	/* The module is not one that may be. */
	return EINVAL;
}

/*
 * Counts work beyond one pass over the nodes, refusing the module as a whole
 * once it asks for more than WGSL_MAX_STEPS.
 */
int
wgsl_validate_steps(
	struct wgsl_validator *validator,
	uint32_t count)
{
	int status;

	/* Compared with what is left, so that the sum cannot overflow. */
	if (count > WGSL_MAX_STEPS - validator->steps) {
		status = wgsl_validate_refuse(validator, validator->module->root, VALIDATE_TOO_LARGE);
		return status;
	}
	validator->steps += count;

	/* Succeeded: the work is within what a module may ask. */
	return 0;
}

/*
 * Notes a warning or an information about a node.  Only the first note of each
 * severity and rule is kept, so a page cannot pile up notices.
 */
int
wgsl_validate_note(
	struct wgsl_validator *validator,
	uint32_t node,
	enum wgsl_severity severity,
	enum wgsl_rule rule,
	const char *text)
{
	const struct wgsl_notice *kept;
	const struct wgsl_token *first;
	const struct wgsl_token *last;
	struct wgsl_notice notice;
	size_t index;
	int status;

	/* A note of this severity and rule is there already. */
	for (index = 0; index < validator->validated->notices.count; index++) {
		kept = wb_vector_at(&validator->validated->notices, index);
		if (kept->severity == severity && kept->rule == rule)
			return 0;
	}

	/* The note is about the bytes the node covers. */
	first = &validator->module->tokens[validator->module->nodes[node].first];
	last = &validator->module->tokens[validator->module->nodes[node].last];
	notice.severity = severity;
	notice.rule = rule;
	notice.offset = first->offset;
	notice.length = last->offset + last->length - first->offset;
	notice.text = text;

	/* Adds it to the list. */
	status = wb_vector_push(&validator->validated->notices, &notice);
	if (status != 0)
		return status;

	/* Succeeded: the note is kept. */
	return 0;
}

/*
 * Reads the two WORDs of a diagnostic control.  A severity that is none of the
 * four is refused at its word; the only rule known by name is
 * derivative_uniformity written as one word, and any other is UNKNOWN.
 */
int
wgsl_validate_control(
	struct wgsl_validator *validator,
	uint32_t severity_word,
	uint32_t rule_word,
	enum wgsl_severity *severity,
	enum wgsl_rule *rule)
{
	size_t index;
	int matches;
	int status;

	/* Finds the severity the first word names. */
	*severity = WGSL_SEVERITY_NONE;
	for (index = 0; index < sizeof(validate_severities) / sizeof(validate_severities[0]); index++) {
		matches = validate_word_is(validator->module, severity_word, validate_severities[index].word);
		if (matches != 0)
			*severity = validate_severities[index].severity;
	}

	/* Refuses a word that names no severity. */
	if (*severity == WGSL_SEVERITY_NONE) {
		status = wgsl_validate_refuse(validator, severity_word, VALIDATE_NO_SEVERITY);
		return status;
	}

	/* A rule of two parts, "name.name", has a second word under the first. */
	*rule = WGSL_RULE_UNKNOWN;
	matches = validate_word_is(validator->module, rule_word, "derivative_uniformity");
	if (matches != 0 && validator->module->nodes[rule_word].a == 0U)
		*rule = WGSL_RULE_DERIVATIVE_UNIFORMITY;

	/* Succeeded: both words are read. */
	return 0;
}

/* Makes every list of the result empty, so that freeing it is safe. */
static void
validate_vectors(
	struct wgsl_validated *validated)
{
	wb_vector_init(&validated->entries, sizeof(struct wgsl_entry));
	wb_vector_init(&validated->notices, sizeof(struct wgsl_notice));
	wb_vector_init(&validated->resources, sizeof(struct wgsl_resource));
	wb_vector_init(&validated->overrides, sizeof(struct wgsl_override));
	wb_vector_init(&validated->io, sizeof(struct wgsl_io_attributes));
	wb_vector_init(&validated->uses, sizeof(uint32_t));
	wb_vector_init(&validated->writes, sizeof(struct wgsl_write));
	wb_vector_init(&validated->pairs, sizeof(struct wgsl_pair));
}

/* Whether the token of a WORD node is spelled as a text. */
static int
validate_word_is(
	const struct wgsl_module *module,
	uint32_t word,
	const char *text)
{
	const char *spelled;
	size_t length;
	size_t wanted;
	int order;

	/* A word of another length is another word. */
	spelled = wgsl_module_text(module, module->nodes[word].token, &length);
	wanted = strlen(text);
	if (length != wanted)
		return 0;

	/* The bytes of one of the same length decide. */
	order = memcmp(spelled, text, wanted);
	if (order != 0)
		return 0;

	/* Succeeded: the word is the text. */
	return 1;
}
