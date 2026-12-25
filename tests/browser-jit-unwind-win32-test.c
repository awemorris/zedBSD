/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that Windows unwinds a stack through the just-in-time compilers'
 * machine code (x86_64 Windows only).
 *
 *   browser-jit-unwind-win32-test
 *
 * A script whose functions are all compiled calls a native function of this
 * program from inside its machine code, which itself was called by C code
 * called by machine code, so that two native frames of machine code lie below
 * it.  From there
 *
 *   walk        a walk frame by frame (RtlLookupFunctionEntry and
 *               RtlVirtualUnwind) goes through both frames, finds an entry in
 *               the system's tables for every frame, and comes to main's
 *               frame with the stack pointer main has; the step out of a frame
 *               of machine code gives the registers and the return address
 *               that are in its slots;
 *   exception   a structured exception goes past them to the handler below
 *               the engine, whose function has its values as they were, and
 *               to no other handler.
 *
 * The walk is what says that the unwind data are right.  The exception says
 * that the system delivers one past the machine code, no more: with wrong data
 * it may come back to a true return address on its way, for a function without
 * an entry is taken for one that moved no register, and still reach the
 * handler.
 *
 * The system's own capture of the stack, RtlCaptureStackBackTrace, is shown and
 * not judged.  Its documentation does not say that it reads the tables a
 * program adds (that of RtlAddGrowableFunctionTable speaks of stack backtraces
 * and does not name it), and on Windows it does not give both frames of machine
 * code where the walk goes through them; under Wine it gives them.
 *
 * The script passes about a number whose bits are an address inside another
 * function's __try: a walk that took a word of a frame for a return address
 * could run that function's filter.
 *
 * Each case makes a heap of its own: one an exception went out of runs nothing
 * any more.  A case takes the configuration of its heap, so that the same
 * cases run for each kind of machine code (unwind_kinds).  The optimizing
 * compiler's kind calls outer often enough first, with the native function
 * doing nothing, for the frames to be versions when it looks; a version keeps
 * its locals below the entry's frame, so the slots of a frame of one begin
 * that many bytes above its stack pointer.
 *
 * Built by the build of the Windows program with the script core's library
 * alone, by a compiler that has __try.  Prints one line per failed check, and
 *
 *   unwind-test: <the number of cases> cases passed
 *
 * when none failed; it ends with 1 otherwise.  What was seen, passed or not, is
 * written to the standard error: the frames of each capture and of each walk,
 * and what the exception did.
 */

#include "vm/jit/jit.h"
#include "vm/jit/masm.h"
#include "vm/jit/opt.h"
#include "vm/internal.h"
#include "js/js.h"
#include "js/builtin.h"

#include "userland/desktop/portable.h"

#include <windows.h>

#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The heap's limit, and the longest script. */
#define UNWIND_HEAP_LIMIT	((size_t)256U * 1024U * 1024U)
#define UNWIND_SOURCE_MAX	1024U

/* The frames a capture asks for, and the steps after which a walk is lost. */
#define UNWIND_FRAMES_MAX	62U
#define UNWIND_STEPS_MAX	512U

/* The native frames of machine code below the native function: the script's, and that of the function forEach calls. */
#define UNWIND_MACHINE_FRAMES	2U

/*
 * A frame of the machine code while it calls, in words from its lowest byte
 * above any locals of the unit (the stack pointer in a unit with none): the 48
 * bytes below the saved registers, then those in the opposite order of their
 * pushes, the return address and the caller's own stack.
 */
#define UNWIND_SLOT_R14		6U
#define UNWIND_SLOT_R13		7U
#define UNWIND_SLOT_R12		8U
#define UNWIND_SLOT_RBX		9U
#define UNWIND_SLOT_RBP		10U
#define UNWIND_SLOT_RETURN	11U
#define UNWIND_SLOT_CALLER	12U

/* The exception of the tests, a code of an application's own. */
#define UNWIND_EXCEPTION	0xe0525754UL

/* The values the function with the handler keeps over an exception. */
#define UNWIND_KEPT		8U

/* What the native function does. */
enum unwind_action {
	UNWIND_WALK,
	UNWIND_RAISE
};

/* A heap of the tests and its realm. */
struct unwind_engine {
	struct vm_heap *heap;
	struct vm_realm *realm;
	vm_value completion;
};

/* A kind of machine code, by what its heaps are configured with over the environment's configuration. */
struct unwind_kind {
	const char *name;
	void (*configure)(struct vm_jit_config *config);
	unsigned warm;			/* the calls of outer before the one that looks */
};

/* A case: it runs in a heap of the configuration, and counts what is wrong. */
struct unwind_case {
	const char *name;
	void (*run)(const struct vm_jit_config *config);
};

static void unwind_check(int condition, const char *what);
static void unwind_configure_baseline(struct vm_jit_config *config);
static void unwind_configure_optimized(struct vm_jit_config *config);
static uint64_t unwind_locals(const struct vm_jit_heap *jit, uint64_t address);
static int unwind_engine_make(struct unwind_engine *engine, const struct vm_jit_config *config);
static int unwind_engine_define(struct unwind_engine *engine, const char *name, vm_value value);
static void unwind_engine_destroy(struct unwind_engine *engine);
static int unwind_engine_run(struct unwind_engine *engine);
static int unwind_native(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void unwind_capture(const struct vm_jit_region *region);
static void unwind_walk(const struct vm_jit_heap *jit);
static int unwind_restored(const CONTEXT *context, uint64_t stack);
static uint64_t unwind_function_begin(uint64_t address);
static int unwind_in_region(const struct vm_jit_region *region, uint64_t address);
static void unwind_print_frame(const struct vm_jit_region *region, uint64_t address);
static void unwind_case_walk(const struct vm_jit_config *config);
static void unwind_case_exception(const struct vm_jit_config *config);
static int unwind_filter(unsigned long code);
static void unwind_plant(void);
static int unwind_planted_filter(void);

/* The machine code's kinds. */
static const struct unwind_kind unwind_kinds[] = {
	{ "baseline", unwind_configure_baseline, 0 },
	{ "optimized", unwind_configure_optimized, 20 }
};

static const struct unwind_case unwind_cases[] = {
	{ "walk", unwind_case_walk },
	{ "exception", unwind_case_exception }
};

/*
 * The script: outer runs in one native frame of machine code, and the function
 * forEach calls, with inner that it calls, in another.  The planted number is
 * a register of each frame, an argument of each call and a term of a sum.
 */
static const char unwind_script[] =
    "function inner(p, i) { var held = p; var sum = p + i; var got = unwindprobe(p, i, held); return got + i + (sum - sum) + (held - p); }"
    " function outer(n) { var total = 0, p = planted; [n, n + 1].forEach(function (x) { var q = p; total = total + inner(q, x); }); return total; }"
    " for (var w = 0; w < warm; w++) outer(5);"
    " outer(5);";

/* What the script gives: the native function gives 100 to each of the two calls, with 5 and with 6. */
#define UNWIND_COMPLETION	211

static int unwind_failures;
static const char *unwind_name = "";
static const void *unwind_stack_base;

/* Where main's function begins, and the stack pointer main has while it calls. */
static uint64_t unwind_main_begin;
static uint64_t unwind_main_stack;

/* What the native function does and how often it was called, and the filters that ran. */
static enum unwind_action unwind_action;
static unsigned unwind_called;
static unsigned unwind_filtered;
static unsigned unwind_planted_filtered;

/* The calls of the native function that do nothing, and the calls of outer before the one that looks. */
static unsigned unwind_quiet;
static unsigned unwind_warm;

/* The address inside unwind_plant's __try, and what keeps the code after it there. */
static uint64_t unwind_planted;
static volatile unsigned unwind_planted_after;

/* The first of the values that are kept, which the compiler cannot know. */
static volatile uint64_t unwind_seed = UINT64_C(0x1122334455667788);

int
main(void)
{
	const struct vm_jit_config *process;
	struct vm_jit_config config;
	CONTEXT context;
	unsigned passed;
	unsigned kind;
	unsigned index;
	int failures;

	/* The bytes as written, without CR before each LF. */
	(void)_setmode(_fileno(stdout), _O_BINARY);
	(void)_setmode(_fileno(stderr), _O_BINARY);

	/* The compilers on, each function compiled at its first call and its code run at once, before the configuration is read. */
	(void)_putenv_s("BROWSER_JIT", "1");
	(void)_putenv_s("BROWSER_JIT_EAGER", "1");
	(void)_putenv_s("BROWSER_JIT_SEAL_BYTES", "0");
	process = vm_jit_config_process();

	/* Where this frame is: the collector scans the stack up to it, and the walks end at it. */
	unwind_stack_base = PORTABLE_FRAME_ADDRESS();
	RtlCaptureContext(&context);
	unwind_main_begin = unwind_function_begin(context.Rip);
	unwind_main_stack = context.Rsp;
	unwind_check(unwind_main_begin != 0U, "main's function is known");
	unwind_plant();
	unwind_check(unwind_planted != 0U, "an address inside a __try");

	/* Each case for each kind of machine code. */
	passed = 0;
	for (kind = 0; kind < sizeof(unwind_kinds) / sizeof(unwind_kinds[0]); kind++) {
		for (index = 0; index < sizeof(unwind_cases) / sizeof(unwind_cases[0]); index++) {
			config = *process;
			unwind_kinds[kind].configure(&config);
			unwind_name = unwind_cases[index].name;
			unwind_called = 0;
			unwind_filtered = 0;
			unwind_planted_filtered = 0;
			unwind_warm = unwind_kinds[kind].warm;
			unwind_quiet = 2U * unwind_warm;
			failures = unwind_failures;
			unwind_cases[index].run(&config);
			unwind_check(unwind_planted_filtered == 0U, "no filter of the planted address ran");
			if (unwind_failures == failures)
				passed++;
			else
				printf("unwind-test: %s, %s: failed\n", unwind_kinds[kind].name, unwind_cases[index].name);
			fflush(stdout);
		}
	}

	/* The summary. */
	if (unwind_failures != 0) {
		printf("unwind-test: %d checks failed\n", unwind_failures);
		return 1;
	}
	printf("unwind-test: %u cases passed\n", passed);
	return 0;
}

/* Counts a check that failed and says which. */
static void
unwind_check(
	int condition,
	const char *what)
{
	/* Nothing is said of one that holds. */
	if (condition)
		return;
	unwind_failures++;
	printf("FAIL %s: %s\n", unwind_name, what);
	fflush(stdout);
}

/* The baseline compiler's machine code. */
static void
unwind_configure_baseline(
	struct vm_jit_config *config)
{
	config->mode = VM_JIT_MODE_BASELINE;
}

/* The optimizing compiler's versions, made at once, their numbers taken for numbers so that their frames have locals. */
static void
unwind_configure_optimized(
	struct vm_jit_config *config)
{
	config->mode = VM_JIT_MODE_OPT;
	config->baseline_calls = 1;
	config->opt_calls = 3;
	config->loop_weight = 1;
	config->opt_assume = VM_JIT_IR_ASSUME_NUMBER;
}

/* Makes a heap of a configuration, its realm with the builtins, the native function and the planted number: 0, or an errno value. */
static int
unwind_engine_make(
	struct unwind_engine *engine,
	const struct vm_jit_config *config)
{
	struct vm_function *function;
	double number;
	int status;

	/* The heap, with the configuration before any code unit. */
	memset(engine, 0, sizeof(*engine));
	engine->completion = VM_VALUE_UNDEFINED;
	status = vm_heap_create(&engine->heap, UNWIND_HEAP_LIMIT);
	if (status != 0)
		return status;
	vm_heap_set_stack_base(engine->heap, unwind_stack_base);
	vm_jit_heap_set_config(engine->heap, config);

	/* The realm and the builtins. */
	status = vm_realm_create(engine->heap, &engine->realm);
	if (status != 0)
		return status;
	status = js_install_builtins(engine->realm);
	if (status != 0)
		return status;

	/* The native function. */
	function = vm_function_create_native(engine->realm, "unwindprobe", 0, unwind_native);
	if (function == NULL)
		return ENOMEM;
	status = unwind_engine_define(engine, "unwindprobe", vm_value_cell(function));
	if (status != 0)
		return status;

	/* The number whose bits are the planted address. */
	memcpy(&number, &unwind_planted, sizeof(number));
	status = unwind_engine_define(engine, "planted", vm_value_double(number));
	if (status != 0)
		return status;

	/* How often outer is called first. */
	status = unwind_engine_define(engine, "warm", vm_value_int32((int32_t)unwind_warm));
	if (status != 0)
		return status;

	/* Succeeded: the script may run. */
	return 0;
}

/* Defines a global of the realm: 0, or an errno value. */
static int
unwind_engine_define(
	struct unwind_engine *engine,
	const char *name,
	vm_value value)
{
	vm_value key;
	int status;

	/* The property of the global object. */
	key = vm_key_from_ascii(engine->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_object_define(engine->heap, engine->realm->global, key, value, VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	return status;
}

/* Gives back a heap and its realm (one an exception went out of too: nothing of it runs again). */
static void
unwind_engine_destroy(
	struct unwind_engine *engine)
{
	/* The realm, then the heap. */
	if (engine->realm != NULL)
		vm_realm_destroy(engine->realm);
	if (engine->heap != NULL)
		vm_heap_destroy(engine->heap);
	engine->realm = NULL;
	engine->heap = NULL;
}

/* Runs the script as a task of its own and gives its status, with the completion in the engine. */
static int
unwind_engine_run(
	struct unwind_engine *engine)
{
	static uint16_t units[UNWIND_SOURCE_MAX];
	struct js_syntax_error error;
	size_t length;
	size_t index;
	int status;

	/* The script, as UTF-16. */
	length = strlen(unwind_script);
	if (length > UNWIND_SOURCE_MAX)
		return E2BIG;
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)unwind_script[index];

	/* The run. */
	(void)vm_heap_task_begin(engine->heap);
	status = js_run_script(engine->realm, units, length, 0, &engine->completion, &error);
	vm_heap_task_end(engine->heap);
	return status;
}

/* The native function the script calls: looks at the stack, or raises the exception.  It gives 100. */
static int
unwind_native(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* What the case asks for, after the calls that only warm the functions. */
	unwind_called++;
	if (unwind_called <= unwind_quiet) {
		*result = vm_value_int32(100);
		return 0;
	}
	if (unwind_action == UNWIND_RAISE) {
		RaiseException(UNWIND_EXCEPTION, 0, 0, NULL);
	} else {
		unwind_capture(&realm->heap->jit.region);
		unwind_walk(&realm->heap->jit);
	}
	*result = vm_value_int32(100);
	return 0;
}

/* Shows the system's capture of the stack: how far it comes is the system's own affair, and nothing is judged by it. */
static void
unwind_capture(
	const struct vm_jit_region *region)
{
	void *frames[UNWIND_FRAMES_MAX];
	unsigned count;
	unsigned index;

	/* The return addresses, the nearest first. */
	count = RtlCaptureStackBackTrace(0, UNWIND_FRAMES_MAX, frames, NULL);

	/* All of them: the last is where the capture ended. */
	fprintf(stderr, "seen: capture %u: %u frames:", unwind_called, count);
	for (index = 0; index < count; index++)
		unwind_print_frame(region, (uint64_t)(uintptr_t)frames[index]);
	fprintf(stderr, "\n");
}

/* A walk by the system's tables goes through the machine code's frames as they are, every frame having an entry, and comes to main's with its stack pointer. */
static void
unwind_walk(
	const struct vm_jit_heap *jit)
{
	const struct vm_jit_region *region;
	uint64_t locals;
	unsigned versioned;
	PRUNTIME_FUNCTION function;
	CONTEXT context;
	DWORD64 image;
	DWORD64 establisher;
	DWORD64 stack;
	void *data;
	unsigned machine;
	unsigned missing;
	unsigned wrong;
	unsigned step;
	int inside;
	int restored;

	/* From here, each step to the caller, until the stack pointer is main's or past it. */
	region = &jit->region;
	versioned = 0;
	RtlCaptureContext(&context);
	machine = 0;
	missing = 0;
	wrong = 0;
	fprintf(stderr, "seen: walk %u:", unwind_called);
	for (step = 0; step < UNWIND_STEPS_MAX && context.Rip != 0U && context.Rsp < unwind_main_stack; step++) {
		unwind_print_frame(region, context.Rip);
		image = 0;
		function = RtlLookupFunctionEntry(context.Rip, &image, NULL);

		/* Each function here has called another, so one with no entry says that the walk is lost. */
		inside = unwind_in_region(region, context.Rip);
		if (inside)
			machine++;
		if (function == NULL) {
			missing++;
			break;
		}

		/* The step, which for a frame of the machine code is held against the frame's slots. */
		stack = context.Rsp;
		locals = 0;
		if (inside)
			locals = unwind_locals(jit, context.Rip);
		if (locals != 0U)
			versioned++;
		data = NULL;
		establisher = 0;
		(void)RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, function, &context, &data, &establisher, NULL);
		if (inside) {
			restored = unwind_restored(&context, stack + locals);
			if (!restored)
				wrong++;
		}
	}

	/* Where it ended, and what the checks are made of. */
	unwind_print_frame(region, context.Rip);
	fprintf(stderr, "\nseen: walk %u: %u steps, %u out of machine code of which %u wrong, %u without an entry\n", unwind_called, step, machine, wrong, missing);
	unwind_check(machine == UNWIND_MACHINE_FRAMES, "walk: the machine code's two frames");
	if (jit->config.mode == VM_JIT_MODE_OPT)
		unwind_check(versioned == UNWIND_MACHINE_FRAMES, "walk: both frames are of versions with locals");
	unwind_check(missing == 0U, "walk: each frame has an entry");
	unwind_check(wrong == 0U, "walk: the machine code's caller as it was");
	unwind_check(context.Rsp == unwind_main_stack, "walk: main's stack pointer");
	unwind_check(unwind_function_begin(context.Rip) == unwind_main_begin, "walk: main's frame");
}

/*
 * Gives the bytes a version keeps its locals in below the entry's frame, when
 * an address is in a version's code, else 0 (the baseline code keeps none).
 */
static uint64_t
unwind_locals(
	const struct vm_jit_heap *jit,
	uint64_t address)
{
	const struct vm_jit_code *state;
	const struct vm_jit_opt *version;
	uint64_t begin;

	for (state = jit->codes; state != NULL; state = state->next) {
		if (state->versions == NULL)
			continue;
		for (version = state->versions->all; version != NULL; version = version->next) {
			begin = (uint64_t)(uintptr_t)version->code;
			if (address < begin || address - begin >= version->size)
				continue;

			/* 8 bytes a slot, rounded up to 16 (vm_masm_frame_take). */
			return ((uint64_t)version->slots * 8U + 15U) & ~(uint64_t)15U;
		}
	}

	return 0;
}

/* Tells whether the state after the step out of a frame of the machine code, whose slots begin at stack, is what they hold. */
static int
unwind_restored(
	const CONTEXT *context,
	uint64_t stack)
{
	const uint64_t *slots;

	/* The return address and the stack above it. */
	slots = (const uint64_t *)(uintptr_t)stack;
	if (context->Rip != slots[UNWIND_SLOT_RETURN])
		return 0;
	if (context->Rsp != stack + UNWIND_SLOT_CALLER * sizeof(slots[0]))
		return 0;

	/* The caller's registers. */
	if (context->Rbp != slots[UNWIND_SLOT_RBP] || context->Rbx != slots[UNWIND_SLOT_RBX])
		return 0;
	if (context->R12 != slots[UNWIND_SLOT_R12] || context->R13 != slots[UNWIND_SLOT_R13])
		return 0;
	return context->R14 == slots[UNWIND_SLOT_R14];
}

/* Gives where the function an address is in begins, or 0 when the system's tables have none. */
static uint64_t
unwind_function_begin(
	uint64_t address)
{
	PRUNTIME_FUNCTION function;
	DWORD64 image;

	/* The entry of the tables. */
	image = 0;
	function = RtlLookupFunctionEntry(address, &image, NULL);
	if (function == NULL)
		return 0;
	return image + function->BeginAddress;
}

/* Tells whether an address is in a region's machine code. */
static int
unwind_in_region(
	const struct vm_jit_region *region,
	uint64_t address)
{
	uint64_t base;

	/* From the base up to what was used. */
	base = (uint64_t)(uintptr_t)region->base;
	if (base == 0U || address < base)
		return 0;
	return address - base < region->used;
}

/* Writes what an address on the stack belongs to: the machine code, main, or a module of the process, with the distance from its beginning. */
static void
unwind_print_frame(
	const struct vm_jit_region *region,
	uint64_t address)
{
	char path[MAX_PATH];
	const char *name;
	HMODULE module;
	uint64_t begin;
	DWORD length;
	BOOL found;
	int inside;

	/* The region of the machine code, which is in no module. */
	inside = unwind_in_region(region, address);
	if (inside) {
		fprintf(stderr, " machine-code+0x%llx", (unsigned long long)(address - (uint64_t)(uintptr_t)region->base));
		return;
	}

	/* The function main. */
	begin = unwind_function_begin(address);
	if (begin == unwind_main_begin) {
		fprintf(stderr, " main+0x%llx", (unsigned long long)(address - begin));
		return;
	}

	/* The module, or none. */
	module = NULL;
	found = GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(uintptr_t)address, &module);
	if (!found || module == NULL) {
		fprintf(stderr, " unknown:0x%llx", (unsigned long long)address);
		return;
	}

	/* Its file's name without the directory. */
	length = GetModuleFileNameA(module, path, MAX_PATH);
	if (length == 0 || length >= MAX_PATH)
		path[0] = '\0';
	name = strrchr(path, '\\');
	if (name == NULL)
		name = path;
	else
		name++;
	fprintf(stderr, " %s+0x%llx", name, (unsigned long long)(address - (uint64_t)(uintptr_t)module));
}

/* The stack is walked from inside the machine code, and the script goes on after it. */
static void
unwind_case_walk(
	const struct vm_jit_config *config)
{
	struct unwind_engine engine;
	int status;

	/* The run. */
	unwind_action = UNWIND_WALK;
	status = unwind_engine_make(&engine, config);
	unwind_check(status == 0, "the heap and its realm");
	if (status == 0) {
		status = unwind_engine_run(&engine);
		unwind_check(status == 0 && engine.completion == vm_value_int32(UNWIND_COMPLETION), "the script's completion");
		unwind_check(unwind_called == unwind_quiet + 2U, "the native function's calls");
		unwind_check(engine.heap->jit.mode != VM_JIT_MODE_OFF, "the compilers are on");
	}
	unwind_engine_destroy(&engine);
}

/* An exception from inside the machine code comes to the handler here, below the engine, with this function's values as they were. */
static void
unwind_case_exception(
	const struct vm_jit_config *config)
{
	struct unwind_engine engine;
	uint64_t kept[UNWIND_KEPT];
	uint64_t first;
	unsigned index;
	unsigned wrong;
	int returned;
	int caught;
	int status;

	/* The values to keep. */
	first = unwind_seed;
	for (index = 0; index < UNWIND_KEPT; index++)
		kept[index] = first + index;

	/* The run, which does not return. */
	unwind_action = UNWIND_RAISE;
	returned = 0;
	caught = 0;
	status = unwind_engine_make(&engine, config);
	unwind_check(status == 0, "the heap and its realm");
	if (status == 0) {
		__try {
			(void)unwind_engine_run(&engine);
			returned = 1;
		} __except (unwind_filter(GetExceptionCode())) {
			caught = 1;
		}
		fprintf(stderr, "seen: exception: raised %u, filter %u, handler %d, returned %d, planted filter %u\n", unwind_called, unwind_filtered, caught, returned, unwind_planted_filtered);
		unwind_check(caught == 1 && returned == 0, "the handler ran");
		unwind_check(unwind_filtered == 1U, "its filter ran once");
		unwind_check(unwind_called == unwind_quiet + 1U, "the native function raised it");
		unwind_check(engine.heap->jit.mode != VM_JIT_MODE_OFF && engine.heap->jit.region.used != 0U, "the compilers are on");
	}

	/* This function's own values. */
	wrong = 0;
	for (index = 0; index < UNWIND_KEPT; index++) {
		if (kept[index] != unwind_seed + index)
			wrong++;
	}
	unwind_check(wrong == 0U && first == unwind_seed, "the values of the handler's function");
	unwind_engine_destroy(&engine);
}

/* The filter of the handler below the engine: it takes the exception of the tests. */
static int
unwind_filter(
	unsigned long code)
{
	/* Any other goes on to the system. */
	if (code != UNWIND_EXCEPTION)
		return EXCEPTION_CONTINUE_SEARCH;
	unwind_filtered++;
	return EXCEPTION_EXECUTE_HANDLER;
}

/* Takes an address inside a __try whose function has returned by the time the exception is raised. */
static void
unwind_plant(void)
{
	CONTEXT context;

	/* Where the capture returns to, with code of the __try after it. */
	__try {
		RtlCaptureContext(&context);
		unwind_planted = context.Rip;
		unwind_planted_after++;
	} __except (unwind_planted_filter()) {
		unwind_planted = 0;
	}
}

/* The filter of the planted address, which is never to run. */
static int
unwind_planted_filter(void)
{
	unwind_planted_filtered++;
	return EXCEPTION_CONTINUE_SEARCH;
}
