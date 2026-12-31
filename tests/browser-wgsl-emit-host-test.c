/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The common part of the translation's host test: the checks' count, the
 * modules kept for spirv-val and read by the drivers' front ends, and the run
 * of every case file.
 *
 * usage: test MODULES SHADERS
 *   MODULES  the directory each module is written into for spirv-val
 *   SHADERS  the directory holding the modules glslc made
 * The exit status is 0 when every check passed, 3 when they passed but no
 * module could be run on a device, 1 when a check failed.
 */

#include "browser-wgsl-emit-host-test.h"
#include "browser-wgsl-emit-chain.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The largest module the test loads, in words, and how many it loads. */
#define HOST_MODULE_WORDS	(1U << 16)
#define HOST_MODULES		32U

/* The most characters of a path. */
#define HOST_PATH		1024U

/* The most allocations one translation is tried with, and the most bindings it is given. */
#define HOST_ALLOCATIONS	10000L
#define HOST_BINDINGS		64U
#define HOST_SETTINGS		32U

/* A source read, checked and validated. */
struct host_source {
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
};

/* The case files, run in order; a bundle adds its function here. */
static void (*const host_cases[])(void) = {
	emit_tools_cases,
	emit_core_cases,
	emit_memory_cases,
	emit_operator_cases,
	emit_number_cases,
	emit_pack_cases,
	emit_call_cases,
	emit_value_cases,
	emit_flow_cases,
	emit_sync_cases,
	emit_sample_cases,
	emit_texel_cases,
	emit_override_cases,
	emit_whole_cases
};

/* The directory of the modules kept for spirv-val and the one of glslc's, from the command line. */
static const char *host_modules;
static const char *host_shaders;

/* The checks made and failed. */
static unsigned host_checks;
static unsigned host_failures;

/* Whether lavapipe is there. */
static int host_device;

/* The modules emit_load handed out, kept until the end, and how many. */
static uint32_t *host_loaded[HOST_MODULES];
static unsigned host_loaded_count;

/* How many modules were kept, which numbers their files. */
static unsigned host_kept;

/* The allocation of a translation that is to fail, counted down (0 for none), and how many were failed. */
static long host_countdown;
static long host_failed_allocations;

/* The seconds the last translation took. */
static double host_seconds;

/* The values the next translation gives overrides, by their names. */
static const char *host_setting_names[HOST_SETTINGS];
static double host_setting_values[HOST_SETTINGS];
static unsigned host_setting_count;

/* Whether the translations are given the places wgsl_emit_bindings numbers. */
static int host_listed;

void *wgsl_test_malloc(size_t size);
void *wgsl_test_calloc(size_t count, size_t size);
void *wgsl_test_realloc(void *pointer, size_t size);

static int host_allocation_fails(void);
static int host_open(const char *name, const char *source, struct host_source *opened);
static void host_close(struct host_source *opened);
static const struct wgsl_entry *host_entry(const struct host_source *opened, const char *name);
static int host_stage(const struct wgsl_entry *entry);
static uint32_t host_settings(const char *name, const struct host_source *opened, struct wgsl_setting *settings);
static size_t host_places(const char *name, const struct host_source *opened, const struct wgsl_entry *entry, struct wgsl_binding *bindings);
static int host_emit(const char *name, const struct host_source *opened, const struct wgsl_entry *entry, uint32_t flags, struct wgsl_emitted *emitted, const char **why);
static int host_compute(const char *name, const char *source, const uint32_t *input, uint32_t input_words, uint32_t *output, uint32_t output_words);

/*
 * Runs every case file and reports the count.
 */
int
main(
	int argc,
	char **argv)
{
	size_t index;
	unsigned loaded;
	int validating;

	/* The two directories. */
	if (argc != 3) {
		fprintf(stderr, "usage: %s MODULES SHADERS\n", argv[0]);
		return 1;
	}
	host_modules = argv[1];
	host_shaders = argv[2];

	/* The device, where the host has lavapipe. */
	host_device = emit_device_open();
	if (!host_device)
		printf("NOT RUN: no lavapipe on this host\n");
	validating = emit_device_validating();
	if (host_device && !validating)
		printf("NOT RUN: no validation layer on this host\n");

	/* Every case file. */
	for (index = 0U; index < sizeof(host_cases) / sizeof(host_cases[0]); index++)
		host_cases[index]();

	/* The device and the loaded modules let go. */
	if (host_device)
		emit_device_close();
	for (loaded = 0U; loaded < host_loaded_count; loaded++)
		free(host_loaded[loaded]);

	/* The counts. */
	printf("%ld allocations of the translations failed one by one\n", host_failed_allocations);
	printf("%u checks, %u failed\n", host_checks, host_failures);
	if (host_failures != 0U)
		return 1;
	if (!host_device)
		return 3;

	/* Succeeded: every check passed. */
	return 0;
}

/*
 * Counts one check.
 */
void
emit_check(
	const char *name,
	int passed,
	const char *detail)
{
	/* A failure prints what was seen. */
	host_checks++;
	if (!passed) {
		host_failures++;
		printf("FAIL %s: %s\n", name, detail);
	}
}

/*
 * Lets the next module's front ends refuse it with this reason.
 */
void
emit_driver_refuses(
	const char *reason)
{
	/* The front ends keep the allowance until the next module. */
	emit_front_allow(reason);
}

/*
 * Lets the next module's front end of one driver refuse it with this reason.
 */
void
emit_driver_refuses_by(
	const char *driver,
	const char *reason)
{
	/* The front ends keep the allowance until the next module. */
	emit_front_allow_driver(driver, reason);
}

/*
 * Keeps a module for spirv-val and reads it with every driver's front end.
 */
int
emit_module(
	const char *name,
	const uint32_t *words,
	size_t count,
	int stage)
{
	char check[HOST_PATH];
	char detail[HOST_PATH];
	const char *driver;
	const char *reason;
	int status;

	/* The file spirv-val reads at the end. */
	emit_keep(name, words, count);

	/* The front ends. */
	driver = NULL;
	reason = NULL;
	status = emit_front_read(words, count, stage, &driver, &reason);
	(void)snprintf(check, sizeof(check), "%s passes the drivers", name);
	(void)snprintf(detail, sizeof(detail), "%s: %s", driver != NULL ? driver : "-", reason != NULL ? reason : "-");
	emit_check(check, status == 0, detail);
	if (status != 0)
		return 0;

	/* Succeeded: every driver takes it. */
	return 1;
}

/*
 * Keeps a module in the directory spirv-val reads.
 */
void
emit_keep(
	const char *name,
	const uint32_t *words,
	size_t count)
{
	char path[HOST_PATH];
	char check[HOST_PATH];
	FILE *file;
	size_t written;
	int closed;

	/* The file spirv-val reads at the end. */
	host_kept++;
	(void)snprintf(path, sizeof(path), "%s/%03u-%s.spv", host_modules, host_kept, name);
	written = 0U;
	file = fopen(path, "wb");
	if (file != NULL) {
		written = fwrite(words, sizeof(uint32_t), count, file);
		closed = fclose(file);
		if (closed != 0)
			written = 0U;
	}
	(void)snprintf(check, sizeof(check), "%s is kept", name);
	emit_check(check, written == count, path);
}

/*
 * Reads the module of this name that glslc made.
 */
const uint32_t *
emit_load(
	const char *name,
	size_t *count)
{
	char path[HOST_PATH];
	uint32_t *words;
	FILE *file;
	size_t read;

	/* The words, from the file the script made. */
	words = NULL;
	read = 0U;
	(void)snprintf(path, sizeof(path), "%s/%s.spv", host_shaders, name);
	file = fopen(path, "rb");
	if (file != NULL && host_loaded_count < HOST_MODULES) {
		words = malloc(HOST_MODULE_WORDS * sizeof(uint32_t));
		if (words != NULL)
			read = fread(words, sizeof(uint32_t), HOST_MODULE_WORDS, file);
	}
	if (file != NULL)
		(void)fclose(file);

	/* Nothing read is a failed check. */
	if (read == 0U) {
		free(words);
		emit_check(name, 0, "the module was not made");
		return NULL;
	}

	/* Succeeded: the module, freed at the end. */
	host_loaded[host_loaded_count] = words;
	host_loaded_count++;
	*count = read;
	return words;
}

/*
 * Tells whether lavapipe is there.
 */
int
emit_with_device(void)
{
	/* Set when the device was opened. */
	return host_device;
}

/* The plain allocator the translation's sources are compiled with. */
void *
wgsl_test_malloc(
	size_t size)
{
	int fails;

	/* Fails when this is the allocation to fail. */
	fails = host_allocation_fails();
	if (fails)
		return NULL;

	/* Succeeded: the host's memory. */
	return malloc(size);
}

/* The zeroing allocator the translation's sources are compiled with. */
void *
wgsl_test_calloc(
	size_t count,
	size_t size)
{
	int fails;

	/* Fails when this is the allocation to fail. */
	fails = host_allocation_fails();
	if (fails)
		return NULL;

	/* Succeeded: the host's memory, zeroed. */
	return calloc(count, size);
}

/* The growing allocator the translation's sources are compiled with. */
void *
wgsl_test_realloc(
	void *pointer,
	size_t size)
{
	int fails;

	/* Fails when this is the allocation to fail. */
	fails = host_allocation_fails();
	if (fails)
		return NULL;

	/* Succeeded: the host's memory, grown. */
	return realloc(pointer, size);
}

/* Counts down to the allocation that is to fail; 1 when this is it. */
static int
host_allocation_fails(void)
{
	/* None is to fail. */
	if (host_countdown <= 0)
		return 0;
	host_countdown--;
	if (host_countdown != 0)
		return 0;

	/* Succeeded: this allocation is the one. */
	host_failed_allocations++;
	return 1;
}

/* Reads, checks and validates a source; a source that does not is a failed check. */
static int
host_open(
	const char *name,
	const char *source,
	struct host_source *opened)
{
	struct wgsl_error error;
	int status;

	/* The three steps before the translation. */
	memset(opened, 0, sizeof(*opened));
	memset(&error, 0, sizeof(error));
	status = wgsl_module_read(source, strlen(source), &opened->module, &error);
	if (status == 0)
		status = wgsl_module_check(opened->module, &opened->checked, &error);
	if (status == 0)
		status = wgsl_module_validate(opened->checked, &opened->validated, &error);
	if (status != 0) {
		emit_check(name, 0, error.text);
		host_close(opened);
		return 0;
	}

	/* Succeeded: the source is ready to translate. */
	return 1;
}

/* Releases what host_open made. */
static void
host_close(
	struct host_source *opened)
{
	/* In the reverse order of making them. */
	wgsl_validated_free(opened->validated);
	wgsl_checked_free(opened->checked);
	wgsl_module_free(opened->module);
	memset(opened, 0, sizeof(*opened));
}

/* The entry point of this name, or the first one; NULL when there is none. */
static const struct wgsl_entry *
host_entry(
	const struct host_source *opened,
	const char *name)
{
	const struct wgsl_entry *entries;
	const char *text;
	size_t length;
	size_t index;
	uint32_t token;
	int differs;

	/* Each entry point's function by its name. */
	entries = (const struct wgsl_entry *)opened->validated->entries.items;
	for (index = 0U; index < opened->validated->entries.count; index++) {
		if (name == NULL)
			return &entries[index];
		token = opened->module->nodes[entries[index].function].token;
		text = wgsl_module_text(opened->module, token, &length);
		if (length != strlen(name))
			continue;
		differs = memcmp(text, name, length);
		if (differs == 0)
			return &entries[index];
	}

	/* None of this name. */
	return NULL;
}

/* The stage of an entry point, as the front ends name it. */
static int
host_stage(
	const struct wgsl_entry *entry)
{
	/* Each WGSL stage. */
	if (entry->shader == WGSL_SHADER_VERTEX)
		return EMIT_STAGE_VERTEX;
	if (entry->shader == WGSL_SHADER_FRAGMENT)
		return EMIT_STAGE_FRAGMENT;

	/* Succeeded: compute. */
	return EMIT_STAGE_COMPUTE;
}

/*
 * Gives a value the next translation gives the override of this name.
 */
void
emit_setting(
	const char *name,
	double value)
{
	/* Kept until a translation takes them. */
	if (host_setting_count >= HOST_SETTINGS) {
		emit_check(name, 0, "too many settings");
		return;
	}
	host_setting_names[host_setting_count] = name;
	host_setting_values[host_setting_count] = value;
	host_setting_count++;
}

/* The settings given, by the OVERRIDE nodes of their names; they are then forgotten. */
static uint32_t
host_settings(
	const char *name,
	const struct host_source *opened,
	struct wgsl_setting *settings)
{
	const struct wgsl_node *nodes;
	const char *text;
	size_t length;
	uint32_t node;
	uint32_t count;
	unsigned index;
	int differs;

	/* Each name among the module's override declarations. */
	nodes = opened->module->nodes;
	count = 0U;
	for (index = 0U; index < host_setting_count; index++) {
		differs = 1;
		for (node = nodes[opened->module->root].b; node != 0U; node = nodes[node].next) {
			if (nodes[node].kind != WGSL_NODE_OVERRIDE)
				continue;
			text = wgsl_module_text(opened->module, nodes[node].token, &length);
			if (length != strlen(host_setting_names[index]))
				continue;
			differs = memcmp(text, host_setting_names[index], length);
			if (differs == 0)
				break;
		}
		if (differs != 0) {
			emit_check(name, 0, "no override of the name set");
			continue;
		}
		settings[count].override = node;
		settings[count].value = host_setting_values[index];
		count++;
	}
	host_setting_count = 0U;

	/* Succeeded: how many. */
	return count;
}

/*
 * The places of the resources: each at the group and binding its attributes
 * give, or in the rows of wgsl_emit_bindings; how many.
 */
static size_t
host_places(
	const char *name,
	const struct host_source *opened,
	const struct wgsl_entry *entry,
	struct wgsl_binding *bindings)
{
	const struct wgsl_resource *resources;
	struct wb_vector rows;
	size_t index;
	size_t count;
	int status;

	/* The rows the translation's own list gives, outside the failing of allocations. */
	if (host_listed) {
		wb_vector_init(&rows, sizeof(*bindings));
		status = wgsl_emit_bindings(opened->validated, entry, &rows);
		count = rows.count;
		if (status != 0 || count > HOST_BINDINGS) {
			emit_check(name, 0, "the bindings are not listed");
			count = 0U;
		}
		if (count != 0U)
			memcpy(bindings, rows.items, count * sizeof(*bindings));
		wb_vector_release(&rows);
		return count;
	}

	/* Each resource at the place its attributes give. */
	resources = (const struct wgsl_resource *)opened->validated->resources.items;
	count = opened->validated->resources.count;
	if (count > HOST_BINDINGS)
		count = HOST_BINDINGS;
	for (index = 0U; index < count; index++) {
		bindings[index].variable = resources[index].variable;
		bindings[index].sampler = 0U;
		bindings[index].set = resources[index].group;
		bindings[index].binding = resources[index].binding;
	}

	/* Succeeded: the places. */
	return count;
}

/*
 * Translates an entry point: first once for each of its allocations failing,
 * which must give ENOMEM and no words, then with none failing.
 */
static int
host_emit(
	const char *name,
	const struct host_source *opened,
	const struct wgsl_entry *entry,
	uint32_t flags,
	struct wgsl_emitted *emitted,
	const char **why)
{
	struct wgsl_binding bindings[HOST_BINDINGS];
	struct wgsl_setting settings[HOST_SETTINGS];
	struct wgsl_emit_request request;
	struct timespec before;
	struct timespec after;
	const char *unheld;
	size_t count;
	long which;
	int status;
	int failed;

	/* The places of the resources. */
	count = host_places(name, opened, entry, bindings);

	/* What to translate. */
	memset(&request, 0, sizeof(request));
	request.validated = opened->validated;
	request.entry = entry;
	request.bindings = bindings;
	request.binding_count = (uint32_t)count;
	request.flags = flags;
	request.settings = settings;
	request.setting_count = host_settings(name, opened, settings);

	/* Each allocation failed once, until a translation makes fewer than the countdown. */
	for (which = 1L; which < HOST_ALLOCATIONS; which++) {
		host_countdown = which;
		status = wgsl_emit(&request, emitted, why);
		failed = host_countdown == 0;
		host_countdown = 0;
		if (!failed) {
			wgsl_emitted_release(emitted);
			break;
		}
		if (status != ENOMEM || emitted->words != NULL) {
			emit_check(name, 0, "a failed allocation did not give ENOMEM and no words");
			wgsl_emitted_release(emitted);
			break;
		}
	}

	/* The translation itself, timed. */
	(void)clock_gettime(CLOCK_MONOTONIC, &before);
	status = wgsl_emit(&request, emitted, why);
	(void)clock_gettime(CLOCK_MONOTONIC, &after);
	host_seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;

	/* Every index of a module given is held below a bound. */
	if (status == 0) {
		unheld = emit_chain_check(emitted->words, emitted->count);
		if (unheld != NULL)
			emit_check(name, 0, unheld);
	}

	/* Succeeded or not: what the translation gave. */
	return status;
}

/*
 * Gives the translations the places wgsl_emit_bindings numbers, or those of
 * the attributes again.
 */
void
emit_list_bindings(
	int listed)
{
	/* Read by host_places. */
	host_listed = listed;
}

/*
 * Gives the seconds the last translation took.
 */
double
emit_seconds(void)
{
	/* Measured around the translation with no allocation failing. */
	return host_seconds;
}

/*
 * Translates the entry point of a source.
 */
int
emit_words(
	const char *name,
	const char *source,
	const char *entry,
	uint32_t flags,
	struct wgsl_emitted *emitted)
{
	const struct wgsl_entry *found;
	struct host_source opened;
	const char *why;
	int status;
	int ready;

	/* The source, and its entry point. */
	memset(emitted, 0, sizeof(*emitted));
	ready = host_open(name, source, &opened);
	if (!ready)
		return 0;
	found = host_entry(&opened, entry);
	if (found == NULL) {
		emit_check(name, 0, "no entry point of this name");
		host_close(&opened);
		return 0;
	}

	/* The translation. */
	why = NULL;
	status = host_emit(name, &opened, found, flags, emitted, &why);
	host_close(&opened);
	emit_check(name, status == 0, why != NULL ? why : "not translated");
	if (status != 0)
		return 0;

	/* Succeeded: the words. */
	return 1;
}

/*
 * Translates an entry point and reads it with the drivers' front ends.
 */
int
emit_only(
	const char *name,
	const char *source,
	const char *entry)
{
	const struct wgsl_entry *found;
	struct host_source opened;
	struct wgsl_emitted emitted;
	const char *why;
	int stage;
	int status;
	int passed;
	int ready;

	/* The source, and its entry point. */
	memset(&emitted, 0, sizeof(emitted));
	ready = host_open(name, source, &opened);
	if (!ready)
		return 0;
	found = host_entry(&opened, entry);
	if (found == NULL) {
		emit_check(name, 0, "no entry point of this name");
		host_close(&opened);
		return 0;
	}

	/* The translation, then what reads it. */
	why = NULL;
	stage = host_stage(found);
	status = host_emit(name, &opened, found, 0U, &emitted, &why);
	host_close(&opened);
	emit_check(name, status == 0, why != NULL ? why : "not translated");
	if (status != 0)
		return 0;
	passed = emit_module(name, emitted.words, emitted.count, stage);
	wgsl_emitted_release(&emitted);

	/* Succeeded or not: what the front ends said. */
	return passed;
}

/*
 * A source the translation refuses.
 */
void
emit_refused(
	const char *name,
	const char *source,
	int status,
	const char *text)
{
	const struct wgsl_entry *found;
	struct host_source opened;
	struct wgsl_emitted emitted;
	const char *why;
	int given;
	int differs;
	int ready;

	/* The source reads, checks and validates. */
	memset(&emitted, 0, sizeof(emitted));
	ready = host_open(name, source, &opened);
	if (!ready)
		return;
	found = host_entry(&opened, NULL);
	if (found == NULL) {
		emit_check(name, 0, "no entry point");
		host_close(&opened);
		return;
	}

	/* The translation refuses it with this status and text. */
	why = NULL;
	given = host_emit(name, &opened, found, 0U, &emitted, &why);
	host_close(&opened);
	differs = 1;
	if (why != NULL)
		differs = strcmp(why, text);
	emit_check(name, given == status && differs == 0 && emitted.words == NULL, why != NULL ? why : "translated");
	wgsl_emitted_release(&emitted);
}

/*
 * Runs a compute entry and compares its output words.
 */
void
emit_run(
	const char *name,
	const char *source,
	const uint32_t *input,
	uint32_t input_words,
	const uint32_t *expected,
	uint32_t expected_words)
{
	uint32_t *output;
	char detail[HOST_PATH];
	uint32_t index;
	int ran;

	/* The output, starting at zero. */
	output = calloc((size_t)expected_words + 1U, sizeof(*output));
	if (output == NULL) {
		emit_check(name, 0, "out of memory");
		return;
	}
	ran = host_compute(name, source, input, input_words, output, expected_words);

	/* Each word as expected. */
	for (index = 0U; ran && index < expected_words; index++) {
		if (output[index] == expected[index])
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %08x, not %08x", index, output[index], expected[index]);
		emit_check(name, 0, detail);
		break;
	}
	free(output);
}

/*
 * Runs a compute entry and compares its output as f32 within a difference.
 */
void
emit_run_near(
	const char *name,
	const char *source,
	const uint32_t *input,
	uint32_t input_words,
	const float *expected,
	uint32_t expected_words,
	float tolerance)
{
	uint32_t *output;
	char detail[HOST_PATH];
	float given;
	float difference;
	float scale;
	uint32_t index;
	int ran;

	/* The output, starting at zero. */
	output = calloc((size_t)expected_words + 1U, sizeof(*output));
	if (output == NULL) {
		emit_check(name, 0, "out of memory");
		return;
	}
	ran = host_compute(name, source, input, input_words, output, expected_words);

	/* Each value within the absolute or the relative difference. */
	for (index = 0U; ran && index < expected_words; index++) {
		memcpy(&given, &output[index], sizeof(given));
		difference = fabsf(given - expected[index]);
		scale = fabsf(expected[index]) * tolerance;
		if (difference <= tolerance || difference <= scale)
			continue;
		(void)snprintf(detail, sizeof(detail), "word %u is %g, not %g", index, (double)given, (double)expected[index]);
		emit_check(name, 0, detail);
		break;
	}
	free(output);
}

/*
 * Draws a picture with the entry points "vs" and "fs".
 */
int
emit_draw(
	const char *name,
	const char *source,
	struct emit_picture *picture)
{
	struct wgsl_emitted vertex;
	struct wgsl_emitted fragment;
	char label[HOST_PATH];
	uint32_t flags;
	int complaints;
	int drawn;
	int ready;
	int passed;

	/* The two modules, the fragment's read first. */
	memset(&vertex, 0, sizeof(vertex));
	memset(&fragment, 0, sizeof(fragment));
	flags = 0U;
	if (picture->points)
		flags = WGSL_EMIT_POINTS;
	(void)snprintf(label, sizeof(label), "%s-fs", name);
	ready = emit_words(label, source, "fs", 0U, &fragment);
	passed = 0;
	if (ready)
		passed = emit_module(label, fragment.words, fragment.count, EMIT_STAGE_FRAGMENT);
	(void)snprintf(label, sizeof(label), "%s-vs", name);
	ready = emit_words(label, source, "vs", flags, &vertex);
	if (ready)
		ready = emit_module(label, vertex.words, vertex.count, EMIT_STAGE_VERTEX);

	/* The drawing, where there is a device, with no complaint of the validation layer. */
	drawn = 0;
	if (ready && passed && host_device) {
		picture->vertex = vertex.words;
		picture->vertex_count = vertex.count;
		picture->fragment = fragment.words;
		picture->fragment_count = fragment.count;
		complaints = emit_device_complaints();
		drawn = emit_device_draw(picture) == 0;
		emit_check(name, drawn && emit_device_complaints() == complaints, "not drawn on the device");
	}
	wgsl_emitted_release(&vertex);
	wgsl_emitted_release(&fragment);

	/* Succeeded or not: whether the pixels are there. */
	return drawn;
}

/* Translates "main" and runs it once over the two storage buffers. */
static int
host_compute(
	const char *name,
	const char *source,
	const uint32_t *input,
	uint32_t input_words,
	uint32_t *output,
	uint32_t output_words)
{
	struct wgsl_emitted emitted;
	struct emit_resource resources[2];
	uint32_t groups[3];
	uint32_t *copy;
	int complaints;
	int status;
	int ready;

	/* The module. */
	ready = emit_words(name, source, "main", 0U, &emitted);
	if (!ready)
		return 0;
	ready = emit_module(name, emitted.words, emitted.count, EMIT_STAGE_COMPUTE);
	copy = calloc((size_t)input_words + 1U, sizeof(*copy));
	if (!ready || !host_device || copy == NULL) {
		free(copy);
		wgsl_emitted_release(&emitted);
		return 0;
	}
	if (input_words != 0U)
		memcpy(copy, input, (size_t)input_words * sizeof(*copy));

	/* The input at binding 0 and the output at binding 1, one group. */
	memset(resources, 0, sizeof(resources));
	resources[0].kind = EMIT_STORAGE;
	resources[0].set = 0U;
	resources[0].binding = 0U;
	resources[0].data = copy;
	resources[0].size = (size_t)input_words * sizeof(*copy);
	resources[1].kind = EMIT_STORAGE;
	resources[1].set = 0U;
	resources[1].binding = 1U;
	resources[1].data = output;
	resources[1].size = (size_t)output_words * sizeof(*output);
	groups[0] = 1U;
	groups[1] = 1U;
	groups[2] = 1U;
	complaints = emit_device_complaints();
	status = emit_device_compute(emitted.words, emitted.count, resources, 2U, groups);
	emit_check(name, status == 0 && emit_device_complaints() == complaints, "not run on the device");
	free(copy);
	wgsl_emitted_release(&emitted);

	/* Succeeded or not: whether the output is there. */
	return status == 0;
}
