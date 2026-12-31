/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the validation of WGSL modules (libbrowser/wgsl/validate.h): the
 * cases of each group of rules (browser-wgsl-validate-*-cases.c), the reading
 * of a diagnostic control, the notices, the count of the work, and mutated
 * sources.
 *
 * Every expected place and text is written by hand from the language's rules,
 * not taken from a run of the code.
 */

#include "browser-wgsl-validate-host-test.h"

#include "wgsl/validate-internal.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most seconds one large source may take, and the runs of the mutation check. */
#define LARGE_SECONDS	5.0
#define MUTATIONS	100000L

/* The most bytes of a mutated source, and the most tokens of a seed. */
#define MUTATION_SIZE	4096U
#define MUTATION_TOKENS	1024U

/* The stack of the thread that takes a large source. */
#define LARGE_STACK	(1024U * 1024U)

/* One large source and what came of it, for the thread that takes it. */
struct large {
	const char *source;
	size_t length;
	int status;
	struct wgsl_error error;
};

/* The tokens of a seed or of a mutated source: where each is spelled. */
struct words {
	const char *text[MUTATION_TOKENS];
	size_t length[MUTATION_TOKENS];
	size_t count;
};

/* The counts the fuzz function keeps of its runs. */
extern long wgsl_validate_fuzz_unparsed;
extern long wgsl_validate_fuzz_unchecked;
extern long wgsl_validate_fuzz_refused;
extern long wgsl_validate_fuzz_accepted;

/* The checks that failed, the checks made, and the allocation that is to fail next (0 for none). */
static int failures;
static long checks;
static long allocation_countdown;

/* The state of the random numbers of the mutation check. */
static uint64_t random_state = 0x9e3779b97f4a7c15ULL;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
void *wgsl_test_malloc(size_t size);
void *wgsl_test_calloc(size_t count, size_t size);
void *wgsl_test_realloc(void *pointer, size_t size);

static int allocation_fails(void);
static void check_place(const char *label, const struct wgsl_error *error, const char *before, const char *at, const char *text);
static void *large_thread(void *argument);
static void check_control(void);
static void check_notes(struct wgsl_validator *validator, const uint32_t *nodes);
static uint32_t random_below(uint32_t bound);
static void words_read(struct words *words, const char *source);
static void words_mutate(struct words *words, const struct words *seed);
static void words_insert(struct words *words, size_t at, const char *text, size_t length);
static size_t words_write(const struct words *words, char *bytes);
static void check_mutations(long times);

/* Sources with every shape of the flow of control and of the attributes, which are accepted. */
static const char *const seeds[] = {
	"var<private> c: bool; var<private> x: i32;\n"
	"fn f() { loop { if c { break; } if c { continue; } x += 1; continuing { x++; break if c; } } }\n",
	"var<private> c: bool;\n"
	"fn f(a: i32) -> i32 { for (var i = 0; i < 4; i++) { switch a { case 1, 2: { continue; } default: { break; } } } return a; }\n",
	"var<private> c: bool;\n"
	"@fragment fn f() { while c { if c { discard; } else if !c { return; } else { break; } } }\n",
	"var<private> c: bool; var<private> x: i32;\n"
	"@compute @workgroup_size(8) fn g() { loop { let s = 1; if c { break; } continuing { x += s; loop { if c { continue; } break; } } } }\n",
	"fn h(a: bool) -> i32 { if a { return 1; } else { return 2; } }\n",
	"diagnostic(off, derivative_uniformity);\n"
	"var<private> c: bool;\n"
	"fn f() { { for (;;) { if c { break; } } } switch 1 { case 1, default: { } } }\n",
	"@group(0) @binding(0) var<uniform> u: vec4f; @group(0) @binding(1) var<storage> s: array<f32>; @id(3) override o: i32 = 2;\n"
	"struct V { @builtin(position) @invariant p: vec4f, @location(0) @interpolate(flat, either) c: vec4f }\n"
	"@vertex fn v(@builtin(vertex_index) i: u32, @location(0) a: vec4f) -> V { return V(a, a); }\n"
	"@diagnostic(off, derivative_uniformity) @fragment fn f(@location(1) @interpolate(linear, centroid) x: f32) -> @location(0) vec4f { return vec4f(x); }\n"
	"@compute @workgroup_size(o, 4) fn g() { @diagnostic(info, a.b) { } }\n",
	"var<workgroup> w: i32; var<private> p: i32; override k = 2;\n"
	"fn g() { w += 1; p = w; } fn h() { g(); } @compute @workgroup_size(k) fn e() { h(); workgroupBarrier(); }\n",
	"@fragment fn f() { discard; }\n",
	"@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler; var<private> x: i32;\n"
	"fn w(p: ptr<function, i32>, a: texture_2d<f32>, b: sampler) { *p += x; let q = &*p; _ = textureSampleLevel(a, b, vec2f(), 0.0); }\n"
	"@fragment fn f() { var y: i32; var v: vec3f; w(&y, t, s); y++; v.x = v.y; _ = v.xy; }\n",
	"var<private> g: bool; var<workgroup> w: i32;\n"
	"fn a(p: ptr<function, bool>, c: bool) -> bool { *p = c && g; return *p; }\n"
	"fn b() -> bool { var v: bool; let q = &v; _ = g && a(q, true); workgroupBarrier(); return v; }\n"
	"@compute @workgroup_size(1) fn e(@builtin(local_invocation_index) i: u32) { _ = b() || i > 0u; _ = workgroupUniformLoad(&w); }\n",
	"var<private> g: bool; var<workgroup> w: i32; @group(0) @binding(0) var<uniform> u: i32;\n"
	"fn f(p: ptr<function, i32>) { *p += 1; }\n"
	"@compute @workgroup_size(1) fn e() { var x = 0; var y = 0;\n"
	"for (var i = 0; i < u; i++) { workgroupBarrier(); f(&x); switch u { case 1: { x = 2; break; } default: { y = x; } }\n"
	"if u > 1 { continue; } else if x > 2 { } else { y++; } }\n"
	"loop { y++; if y > u { break; } continuing { @diagnostic(off, derivative_uniformity) { f(&x); } break if y > 10; } }\n"
	"while x < u { x++; } if g { _ = x; return; } _ = y; }\n"
};

int
main(
	int argument_count,
	char **arguments)
{
	long times;

	/* A factor of the mutation runs, for a machine where the fuzzer does not link. */
	times = 1;
	if (argument_count > 1)
		times = atol(arguments[1]);

	/* The rules, then what the steps share, then the mutations. */
	validate_flow_cases();
	validate_attribute_cases();
	validate_uses_cases();
	validate_entry_cases();
	validate_alias_cases();
	validate_uniform_cases();
	validate_uniform_flow_cases();
	check_control();
	check_mutations(MUTATIONS * times);

	/* Reports how the checks went. */
	printf("checks: %ld\n", checks);
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		printf("browser-wgsl-validate-host-test: FAIL\n");
		return 1;
	}
	printf("browser-wgsl-validate-host-test: PASS\n");

	/* Succeeded: every check held. */
	return 0;
}

/* Counts a check and tells one that does not hold. */
void
check(
	int condition,
	const char *what,
	const char *detail)
{
	/* A check that holds is only counted. */
	checks++;
	if (condition != 0)
		return;

	/* The first of the failures are told. */
	failures++;
	if (failures <= 60)
		printf("FAIL: %s: %s\n", what, detail);
}

/* Reads, checks and validates a source; the parts that were made are kept for validate_close. */
int
validate_open(
	const char *source,
	struct wgsl_module **module,
	struct wgsl_checked **checked,
	struct wgsl_validated **validated)
{
	struct wgsl_error error;
	size_t length;
	int status;

	/* Nothing is made yet. */
	*module = NULL;
	*checked = NULL;
	*validated = NULL;

	/* Reads the tree. */
	memset(&error, 0, sizeof(error));
	length = strlen(source);
	status = wgsl_module_read(source, length, module, &error);
	if (status != 0) {
		printf("  the source does not parse: %s at %u\n", error.text, error.offset);
		return status;
	}

	/* Checks its declarations. */
	status = wgsl_module_check(*module, checked, &error);
	if (status != 0) {
		printf("  the source does not check: %s at %u,%u\n", error.text, error.offset, error.length);
		return status;
	}

	/* Validates it. */
	status = wgsl_module_validate(*checked, validated, &error);
	if (status != 0) {
		printf("  the source does not validate: %s at %u,%u\n", error.text, error.offset, error.length);
		return status;
	}

	/* Succeeded: all three are there. */
	return 0;
}

/* Frees what validate_open made. */
void
validate_close(
	struct wgsl_module *module,
	struct wgsl_checked *checked,
	struct wgsl_validated *validated)
{
	wgsl_validated_free(validated);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* A source that is accepted and says nothing. */
void
validate_good(
	const char *label,
	const char *source)
{
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	int status;

	/* Takes the source and looks at what it was told. */
	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, label, source);
	if (status == 0)
		check(validated->notices.count == 0U, label, "no notice");
	validate_close(module, checked, validated);
}

/* A source the reading and the checking take, which the validation refuses at its middle part. */
void
validate_bad(
	const char *label,
	const char *before,
	const char *at,
	const char *after,
	const char *text)
{
	static struct wgsl_validated *const untouched = (struct wgsl_validated *)&untouched;
	static char source[VALIDATE_SOURCE_SIZE];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_error error;
	size_t length;
	int status;

	/* The source is made of the three parts. */
	snprintf(source, sizeof(source), "%s%s%s", before, at, after);

	/* It is one the earlier stages take. */
	module = NULL;
	checked = NULL;
	length = strlen(source);
	status = wgsl_module_read(source, length, &module, &error);
	check(status == 0, label, source);
	if (status != 0)
		return;
	status = wgsl_module_check(module, &checked, &error);
	check(status == 0, label, source);
	if (status != 0) {
		printf("  the source does not check: %s at %u,%u\n", error.text, error.offset, error.length);
		wgsl_module_free(module);
		return;
	}

	/* The validation refuses it where the middle part is, and gives nothing. */
	validated = untouched;
	memset(&error, 0, sizeof(error));
	status = wgsl_module_validate(checked, &validated, &error);
	check(status == EINVAL, label, source);
	if (status == EINVAL)
		check_place(label, &error, before, at, text);
	check(validated == untouched, label, "a refusal leaves the result alone");
	if (status == 0)
		wgsl_validated_free(validated);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* A source that is accepted with one notice about its middle part. */
void
validate_noted(
	const char *label,
	const char *before,
	const char *at,
	const char *after,
	enum wgsl_severity severity,
	const char *text)
{
	static char source[VALIDATE_SOURCE_SIZE];
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	const struct wgsl_notice *notice;
	int status;

	/* The source is made of the three parts and accepted. */
	snprintf(source, sizeof(source), "%s%s%s", before, at, after);
	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, label, source);
	if (status != 0) {
		validate_close(module, checked, validated);
		return;
	}

	/* One notice, about the middle part. */
	check(validated->notices.count == 1U, label, "one notice");
	if (validated->notices.count == 1U) {
		notice = wb_vector_at(&validated->notices, 0U);
		check(notice->severity == severity, label, "the notice's severity");
		check(notice->offset == strlen(before) && notice->length == strlen(at), label, "the notice's place");
		check(strcmp(notice->text, text) == 0, label, notice->text);
	}
	validate_close(module, checked, validated);
}

/* Reads, checks and validates a large source on a 1 MiB stack within the time it may take. */
void
validate_large(
	const char *label,
	const char *source,
	size_t length)
{
	struct large large;
	struct timespec before;
	struct timespec after;
	pthread_attr_t attributes;
	pthread_t thread;
	double seconds;
	int error;
	int fits;

	/* The thread has the small stack a page's shader may be taken on. */
	memset(&large, 0, sizeof(large));
	large.source = source;
	large.length = length;
	pthread_attr_init(&attributes);
	pthread_attr_setstacksize(&attributes, LARGE_STACK);
	clock_gettime(CLOCK_MONOTONIC, &before);
	error = pthread_create(&thread, &attributes, large_thread, &large);
	check(error == 0, label, "a thread");
	if (error != 0)
		return;
	pthread_join(thread, NULL);
	clock_gettime(CLOCK_MONOTONIC, &after);
	pthread_attr_destroy(&attributes);

	/* It is taken, or refused only for asking for too much work. */
	seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
	printf("large %s: %zu bytes, %.3f s, %d %s\n", label, length, seconds, large.status, large.error.text);
	fits = 0;
	if (large.status == 0)
		fits = 1;
	else if (large.status == EINVAL && strcmp(large.error.text, "the module is too large to check") == 0)
		fits = 1;
	check(fits != 0, label, large.error.text);
	check(seconds < LARGE_SECONDS, label, "takes too long");
}

/* Sets the allocation that is to fail: the which-th from now, or none for 0. */
void
validate_fail_allocation(
	long which)
{
	allocation_countdown = which;
}

/* Fails each allocation of the validation of one source in turn. */
void
validate_allocations(
	const char *label,
	const char *source)
{
	static struct wgsl_validated *const untouched = (struct wgsl_validated *)&untouched;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct wgsl_error error;
	long which;
	int status;

	/* The source is read and checked without failures. */
	status = validate_open(source, &module, &checked, &validated);
	check(status == 0, label, source);
	wgsl_validated_free(validated);
	if (status != 0) {
		validate_close(module, checked, NULL);
		return;
	}

	/* Fails the first allocation, then the second, until none is left to fail. */
	for (which = 1; which < 1000; which++) {
		validated = untouched;
		allocation_countdown = which;
		status = wgsl_module_validate(checked, &validated, &error);
		allocation_countdown = 0;
		if (status == 0) {
			wgsl_validated_free(validated);
			break;
		}
		check(status == ENOMEM, label, "a failed allocation gives ENOMEM");
		check(validated == untouched, label, "a failure leaves the result alone");
	}
	printf("%s: %ld allocations failed one by one\n", label, which - 1);
	check(which >= 3 && which < 1000, label, "the result, its array and its lists are allocated");
	validate_close(module, checked, NULL);
}

/* The plain allocator the wrapped sources are compiled with. */
void *
wgsl_test_malloc(
	size_t size)
{
	int fails;

	/* Fails when this is the allocation to fail. */
	fails = allocation_fails();
	if (fails != 0)
		return NULL;

	/* Succeeded: the memory of the C library. */
	return malloc(size);
}

/* The zeroing allocator the wrapped sources are compiled with. */
void *
wgsl_test_calloc(
	size_t count,
	size_t size)
{
	int fails;

	/* Fails when this is the allocation to fail. */
	fails = allocation_fails();
	if (fails != 0)
		return NULL;

	/* Succeeded: the memory of the C library. */
	return calloc(count, size);
}

/* The growing allocator the wrapped sources are compiled with. */
void *
wgsl_test_realloc(
	void *pointer,
	size_t size)
{
	int fails;

	/* Fails when this is the allocation to fail. */
	fails = allocation_fails();
	if (fails != 0)
		return NULL;

	/* Succeeded: the memory of the C library. */
	return realloc(pointer, size);
}

/* Counts down to the allocation that is to fail; 1 when this is it. */
static int
allocation_fails(void)
{
	if (allocation_countdown <= 0)
		return 0;
	allocation_countdown--;
	if (allocation_countdown != 0)
		return 0;

	/* Succeeded: this allocation is the one. */
	return 1;
}

/* Checks that a refusal is where the middle part is, with its text. */
static void
check_place(
	const char *label,
	const struct wgsl_error *error,
	const char *before,
	const char *at,
	const char *text)
{
	uint32_t offset;
	uint32_t length;
	int same;

	offset = (uint32_t)strlen(before);
	length = (uint32_t)strlen(at);
	same = 0;
	if (error->offset == offset && error->length == length && strcmp(error->text, text) == 0)
		same = 1;
	check(same, label, at);
	if (same == 0)
		printf("  wanted %u,%u '%s'\n  got    %u,%u '%s'\n", offset, length, text, error->offset, error->length, error->text);
}

/* Reads, checks and validates a large source. */
static void *
large_thread(
	void *argument)
{
	struct large *large;
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	int status;

	large = argument;
	module = NULL;
	status = wgsl_module_read(large->source, large->length, &module, &large->error);
	if (status == 0) {
		checked = NULL;
		status = wgsl_module_check(module, &checked, &large->error);
		if (status == 0) {
			validated = NULL;
			status = wgsl_module_validate(checked, &validated, &large->error);
			if (status == 0)
				wgsl_validated_free(validated);
			wgsl_checked_free(checked);
		}
		wgsl_module_free(module);
	}
	large->status = status;

	/* Succeeded: the status is in the argument. */
	return NULL;
}

/* The words of a diagnostic control, the notices kept, and the count of the work. */
static void
check_control(void)
{
	static const char source[] =
		"diagnostic(error, derivative_uniformity); diagnostic(off, derivative_uniformity.x);\n"
		"diagnostic(warning, foo); diagnostic(info, derivative_uniformity);\n"
		"diagnostic(fatal, derivative_uniformity); fn f() {}\n";
	static const enum wgsl_severity severities[] = { WGSL_SEVERITY_ERROR, WGSL_SEVERITY_OFF, WGSL_SEVERITY_WARNING, WGSL_SEVERITY_INFO };
	static const enum wgsl_rule rules[] = { WGSL_RULE_DERIVATIVE_UNIFORMITY, WGSL_RULE_UNKNOWN, WGSL_RULE_UNKNOWN, WGSL_RULE_DERIVATIVE_UNIFORMITY };
	struct wgsl_module *module;
	struct wgsl_checked *checked;
	struct wgsl_validated validated;
	struct wgsl_validator validator;
	struct wgsl_error error;
	enum wgsl_severity severity;
	enum wgsl_rule rule;
	const char *fatal;
	uint32_t directives[5];
	uint32_t node;
	uint32_t count;
	uint32_t index;
	int status;

	/* The source is read and checked; the validator is set up by hand. */
	module = NULL;
	checked = NULL;
	status = wgsl_module_read(source, strlen(source), &module, &error);
	check(status == 0, "control", "parses");
	if (status != 0)
		return;
	status = wgsl_module_check(module, &checked, &error);
	check(status == 0, "control", error.text);
	if (status != 0) {
		wgsl_module_free(module);
		return;
	}
	memset(&validated, 0, sizeof(validated));
	wb_vector_init(&validated.notices, sizeof(struct wgsl_notice));
	memset(&validator, 0, sizeof(validator));
	validator.checked = checked;
	validator.module = module;
	validator.validated = &validated;
	validator.error = &error;

	/* The directives in the order of the source. */
	count = 0;
	for (node = 1U; node < module->node_count; node++) {
		if (module->nodes[node].kind == WGSL_NODE_DIAGNOSTIC && count < 5U) {
			directives[count] = node;
			count++;
		}
	}
	check(count == 5U, "control", "five directives");
	if (count == 5U) {
		for (index = 0; index < 4U; index++) {
			severity = WGSL_SEVERITY_NONE;
			rule = WGSL_RULE_UNNAMED;
			status = wgsl_validate_control(&validator, module->nodes[directives[index]].a, module->nodes[directives[index]].b,
						       &severity, &rule);
			check(status == 0 && severity == severities[index] && rule == rules[index], "control", "the words of a directive");
		}

		/* A severity that is none is refused at its word. */
		memset(&error, 0, sizeof(error));
		status = wgsl_validate_control(&validator, module->nodes[directives[4]].a, module->nodes[directives[4]].b,
					       &severity, &rule);
		fatal = strstr(source, "fatal");
		check(status == EINVAL, "control", "no such severity");
		check(error.offset == (uint32_t)(fatal - source) && error.length == 5U, "control", "the place of the severity");
		check(strcmp(error.text, "a severity must be error, warning, info or off") == 0, "control", error.text);
		check_notes(&validator, directives);
	}

	/* The work up to the most is taken; one more step refuses the module as a whole. */
	memset(&error, 0, sizeof(error));
	status = wgsl_validate_steps(&validator, WGSL_MAX_STEPS);
	check(status == 0, "steps", "the most");
	status = wgsl_validate_steps(&validator, 1U);
	check(status == EINVAL, "steps", "one more");
	check(strcmp(error.text, "the module is too large to check") == 0, "steps", error.text);
	check(error.offset == 0U && error.length == strlen(source), "steps", "the whole module");

	wb_vector_release(&validated.notices);
	wgsl_checked_free(checked);
	wgsl_module_free(module);
}

/* Only the first notice of each severity and rule is kept, about its node. */
static void
check_notes(
	struct wgsl_validator *validator,
	const uint32_t *nodes)
{
	const struct wgsl_notice *notice;
	int status;

	/* Two of one severity and rule, then one of another rule and one of another severity. */
	status = wgsl_validate_note(validator, nodes[1], WGSL_SEVERITY_WARNING, WGSL_RULE_UNKNOWN, "first");
	check(status == 0, "notes", "the first");
	status = wgsl_validate_note(validator, nodes[2], WGSL_SEVERITY_WARNING, WGSL_RULE_UNKNOWN, "second");
	check(status == 0, "notes", "the second");
	status = wgsl_validate_note(validator, nodes[2], WGSL_SEVERITY_WARNING, WGSL_RULE_DERIVATIVE_UNIFORMITY, "third");
	check(status == 0, "notes", "another rule");
	status = wgsl_validate_note(validator, nodes[2], WGSL_SEVERITY_INFO, WGSL_RULE_UNKNOWN, "fourth");
	check(status == 0, "notes", "another severity");
	check(validator->validated->notices.count == 3U, "notes", "three are kept");
	if (validator->validated->notices.count != 3U)
		return;
	notice = wb_vector_at(&validator->validated->notices, 0U);
	check(strcmp(notice->text, "first") == 0, "notes", notice->text);
	check(notice->offset == validator->module->tokens[validator->module->nodes[nodes[1]].first].offset, "notes", "the node's place");
}

/* A random number below a bound, from a fixed seed. */
static uint32_t
random_below(
	uint32_t bound)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;

	/* Succeeded: a number of the sequence. */
	return (uint32_t)(random_state % bound);
}

/* Takes the tokens of a seed apart. */
static void
words_read(
	struct words *words,
	const char *source)
{
	struct wgsl_token *tokens;
	struct wgsl_error error;
	uint32_t count;
	uint32_t index;
	int status;

	words->count = 0;
	tokens = NULL;
	count = 0;
	status = wgsl_tokens_read(source, strlen(source), &tokens, &count, &error);
	check(status == 0, "a seed", "has tokens");
	if (status != 0)
		return;

	/* Every token but the END. */
	for (index = 0; index < count && words->count < MUTATION_TOKENS; index++) {
		if (tokens[index].kind == WGSL_TOKEN_END)
			continue;
		words->text[words->count] = source + tokens[index].offset;
		words->length[words->count] = tokens[index].length;
		words->count++;
	}
	free(tokens);
}

/* Puts a token at a place, when there is room. */
static void
words_insert(
	struct words *words,
	size_t at,
	const char *text,
	size_t length)
{
	if (words->count >= MUTATION_TOKENS)
		return;
	memmove(&words->text[at + 1U], &words->text[at], (words->count - at) * sizeof(words->text[0]));
	memmove(&words->length[at + 1U], &words->length[at], (words->count - at) * sizeof(words->length[0]));
	words->text[at] = text;
	words->length[at] = length;
	words->count++;
}

/* Swaps two tokens, takes one away, or adds one of the seed, or adds a statement about the flow of control. */
static void
words_mutate(
	struct words *words,
	const struct words *seed)
{
	static const char *const statements[] = {
		"break ;", "continue ;", "return ;", "discard ;", "break if c ;", "{ break ; }", "loop { }", "loop { continue ; }",
		"loop { break ; continuing { continue ; } }", "loop { return ; }", "if c { return ; }", "if c { break ; }",
		"if c { continue ; }", "continuing { break ; }", "continuing { return ; }", "switch 1 { default : { continue ; } }",
		"while c { }", "for ( ; ; ) { }", "let s = 1 ;", "return 1 ;"
	};
	static const char *const pieces[] = {
		"loop {", "}", "{", ";", "if c {", "else {", "continuing {", "default", "case 1",
		"@group ( 0 )", "@binding ( 1 )", "@id ( 3 )", "@location ( 0 )", "@builtin ( position )", "@interpolate ( flat )", "@invariant",
		"@vertex", "@fragment", "@must_use", "@workgroup_size ( 1 )", "@diagnostic ( off , a )", "- 1", "4u"
	};
	const char *text;
	size_t length;
	size_t at;
	size_t other;
	uint32_t choice;
	uint32_t tries;

	if (words->count < 2U)
		return;
	choice = random_below(100U);
	at = random_below((uint32_t)words->count);
	if (choice < 5U) {
		other = random_below((uint32_t)words->count);
		text = words->text[at];
		length = words->length[at];
		words->text[at] = words->text[other];
		words->length[at] = words->length[other];
		words->text[other] = text;
		words->length[other] = length;
		return;
	}
	if (choice < 15U) {
		memmove(&words->text[at], &words->text[at + 1U], (words->count - at - 1U) * sizeof(words->text[0]));
		memmove(&words->length[at], &words->length[at + 1U], (words->count - at - 1U) * sizeof(words->length[0]));
		words->count--;
		return;
	}
	if (choice < 20U) {
		other = random_below((uint32_t)seed->count);
		words_insert(words, at, seed->text[other], seed->length[other]);
		return;
	}
	if (choice < 25U) {
		text = pieces[random_below((uint32_t)(sizeof(pieces) / sizeof(pieces[0])))];
		words_insert(words, at, text, strlen(text));
		return;
	}

	/* A whole statement goes after a token that ends a statement or opens a block. */
	for (tries = 0; tries < words->count; tries++) {
		at = (at + 1U) % words->count;
		if (words->length[at] == 1U && strchr("{};", words->text[at][0]) != NULL)
			break;
	}
	text = statements[random_below((uint32_t)(sizeof(statements) / sizeof(statements[0])))];
	words_insert(words, at + 1U, text, strlen(text));
}

/* Writes the tokens with spaces between them; the length, which fits MUTATION_SIZE. */
static size_t
words_write(
	const struct words *words,
	char *bytes)
{
	size_t length;
	size_t index;

	length = 0;
	for (index = 0; index < words->count; index++) {
		if (length + words->length[index] + 1U > MUTATION_SIZE)
			break;
		memcpy(bytes + length, words->text[index], words->length[index]);
		length += words->length[index];
		bytes[length] = ' ';
		length++;
	}

	/* Succeeded: the bytes written. */
	return length;
}

/* Sources whose tokens are moved about, taken as the fuzzer takes them. */
static void
check_mutations(
	long times)
{
	static struct words words;
	static struct words seed;
	static char bytes[MUTATION_SIZE];
	size_t count;
	size_t length;
	uint32_t pick;
	uint32_t changes;
	uint32_t index;
	long run;

	/* The seeds themselves are accepted. */
	count = sizeof(seeds) / sizeof(seeds[0]);
	for (index = 0; index < count; index++)
		validate_good("a seed", seeds[index]);

	wgsl_validate_fuzz_unparsed = 0;
	wgsl_validate_fuzz_unchecked = 0;
	wgsl_validate_fuzz_refused = 0;
	wgsl_validate_fuzz_accepted = 0;

	/* Each run changes a seed in one to three places. */
	for (run = 0; run < times; run++) {
		pick = random_below((uint32_t)count);
		words_read(&seed, seeds[pick]);
		words = seed;
		changes = 1U + random_below(3U);
		for (index = 0; index < changes; index++)
			words_mutate(&words, &seed);
		length = words_write(&words, bytes);
		LLVMFuzzerTestOneInput((const uint8_t *)bytes, length);
	}
	printf("mutations: %ld runs, unparsed %ld, refused by the check %ld, refused by the validation %ld, accepted %ld\n",
	       times, wgsl_validate_fuzz_unparsed, wgsl_validate_fuzz_unchecked, wgsl_validate_fuzz_refused,
	       wgsl_validate_fuzz_accepted);
	check(wgsl_validate_fuzz_accepted > times / 100, "mutations", "at least one in a hundred is accepted");
	check(wgsl_validate_fuzz_refused > times / 100, "mutations", "at least one in a hundred is refused by the validation");
}
