/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The script tools of the test suites (<browser/browser.h>, browser_script_tool;
 * moved out of /usr/bin/browser's main.c when the engine became libbrowser,
 * ws074-p057): a JavaScript file run in a realm of its own with print (the
 * test262 runner's --js), its syntax tree (--dump=ast), its compiled
 * code (--dump=code), its tokens (--dump=tokens), its tree with where each node is
 * (--dump=ast-positions), or the check that each function parsed again by itself has the
 * tree it has in the whole (--dump=ast-functions), written to standard output.  What goes wrong is
 * written to standard error in the forms the runners read.
 */

#include "js/js.h"
#include "js/lazy.h"
#include "vm/bytecode.h"
#include "base/os-error.h"

#include <browser/browser.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The most live bytes a script run by the tool may keep in its heap. */
#define TOOL_HEAP_LIMIT		((size_t)1024U * 1024U * 1024U)

/* What the last jitselftest's mode counted (jitdetail). */
static int64_t tool_jit_detail;

static int tool_dump_ast(const char *path, unsigned how, int positions);
static int tool_dump_functions(const char *path, unsigned how);
static int tool_dump_tokens(const char *path, unsigned how);
static int tool_run(const char *path, unsigned how, int dump_code, const void *stack_base);
static int tool_run_script(struct vm_realm *realm, const char *path, const struct wb_units *units, unsigned how, vm_value *completion, struct js_syntax_error *error);
static int tool_run_finalizations(struct vm_cover cover, struct vm_realm *realm);
static int tool_report(struct vm_realm *realm, const char *path, int status, const struct js_syntax_error *error);
static void tool_report_job(struct vm_realm *realm, vm_value exception, void *context);
static int tool_dump_code(struct vm_realm *realm, const struct wb_units *units, unsigned how, int full, struct js_syntax_error *error);
static int tool_dump_unit(const struct vm_code *code, struct wb_buffer *out);
static int tool_read(const char *path, struct wb_units *units);
static int tool_define_hooks(struct vm_realm *realm);
static int tool_hook_gc(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_clear_kept(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_stress(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_stats(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_verify(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_move(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_minor(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_tenure(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_number(struct vm_realm *realm, const vm_value *args, unsigned count, double most, size_t *number);
static int tool_hook_minor_every(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_pin(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_fail_promote(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_jit_selftest(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_jit_detail(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_hook_jit_mode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tool_import(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * Runs a JavaScript file, or writes its syntax tree or its code, as the
 * program's script modes do.
 *
 * Returns the program's exit status: 0, 1 for a script that failed or
 * could not be read, 2 for a misuse.
 */
int
browser_script_tool(
	enum browser_script_tool tool,
	const char *path,
	unsigned flags,
	const void *stack_base)
{
	unsigned how;
	int status;

	/* The parser's flags. */
	how = 0;
	if ((flags & BROWSER_SCRIPT_STRICT) != 0U)
		how |= JS_PARSE_STRICT;
	if ((flags & BROWSER_SCRIPT_MODULE) != 0U)
		how |= JS_PARSE_MODULE;

	/* The syntax tree. */
	if (tool == BROWSER_SCRIPT_DUMP_AST) {
		status = tool_dump_ast(path, how, 0);
		return status;
	}

	/* The syntax tree with where each node is, and the check that each function parsed again by itself has the tree it has in the whole. */
	if (tool == BROWSER_SCRIPT_DUMP_AST_POSITIONS) {
		status = tool_dump_ast(path, how, 1);
		return status;
	}
	if (tool == BROWSER_SCRIPT_DUMP_AST_FUNCTIONS) {
		status = tool_dump_functions(path, how);
		return status;
	}

	/* The tokens. */
	if (tool == BROWSER_SCRIPT_DUMP_TOKENS) {
		status = tool_dump_tokens(path, how);
		return status;
	}

	/* How functions are compiled: a dump of the code is of the whole compile unless --lazy-all asks for stubs (all compiled before it is written); a run goes by the environment unless it does. */
	if (tool == BROWSER_SCRIPT_DUMP_CODE || tool == BROWSER_SCRIPT_DUMP_CODE_FULL)
		js_lazy_set_mode((flags & BROWSER_SCRIPT_LAZY_ALL) != 0U ? JS_LAZY_MODE_ALL : JS_LAZY_MODE_OFF);
	else if ((flags & BROWSER_SCRIPT_LAZY_ALL) != 0U)
		js_lazy_set_mode(JS_LAZY_MODE_ALL);

	/* A run, or the dump of the code. */
	if (tool == BROWSER_SCRIPT_DUMP_CODE)
		status = tool_run(path, how, 1, stack_base);
	else if (tool == BROWSER_SCRIPT_DUMP_CODE_FULL)
		status = tool_run(path, how, 2, stack_base);
	else
		status = tool_run(path, how, 0, stack_base);

	/* The exit status of the run. */
	return status;
}

/* Parses a script and writes its syntax tree, or its syntax error (exit status 1). */
static int
tool_dump_ast(
	const char *path,
	unsigned how,
	int positions)
{
	struct wb_buffer out;
	struct wb_units units;
	struct js_program program;
	struct js_syntax_error error;
	int status;

	/* A dump needs a file. */
	if (path == NULL) {
		fprintf(stderr, "browser: a file to parse is needed\n");
		return 2;
	}

	/* The file, as UTF-16. */
	status = tool_read(path, &units);
	if (status != 0)
		return 1;

	/* The parse; a syntax error is the dump's answer. */
	status = js_parse(units.data, units.length, how, &program, &error);
	if (status == EINVAL) {
		printf("SyntaxError: %s:%u:%u: %s\n", path, error.line, error.column, error.message);
		wb_units_release(&units);
		return 1;
	}

	/* Any other failure of the parse. */
	if (status != 0) {
		fprintf(stderr, "browser: cannot parse %s: %s\n", path, wb_os_error_text(status));
		wb_units_release(&units);
		return 1;
	}

	/* The tree as text, written when it could be made. */
	wb_buffer_init(&out);
	if (positions)
		status = js_dump_positions(program.root, &out);
	else
		status = js_dump(program.root, &out);
	if (status == 0)
		fwrite(wb_buffer_string(&out), 1, out.length, stdout);

	/* The text, the tree and the source are no longer needed. */
	wb_buffer_release(&out);
	js_program_release(&program);
	wb_units_release(&units);
	if (status != 0)
		return 1;

	/* Succeeded: the tree is written. */
	return 0;
}

/* Parses a script and each of its functions again by itself, and writes what differs (exit status 1 when something does). */
static int
tool_dump_functions(
	const char *path,
	unsigned how)
{
	struct wb_buffer out;
	struct wb_units units;
	struct js_syntax_error error;
	size_t mismatches;
	int status;

	/* A check needs a file. */
	if (path == NULL) {
		fprintf(stderr, "browser: a file to parse is needed\n");
		return 2;
	}

	/* The file, as UTF-16. */
	status = tool_read(path, &units);
	if (status != 0)
		return 1;

	/* The check; a syntax error of the whole source is its answer too. */
	wb_buffer_init(&out);
	status = js_dump_functions(units.data, units.length, how, &out, &error, &mismatches);
	fwrite(wb_buffer_string(&out), 1, out.length, stdout);
	if (status == EINVAL)
		printf("SyntaxError: %s:%u:%u: %s\n", path, error.line, error.column, error.message);
	wb_buffer_release(&out);
	wb_units_release(&units);
	if (status != 0 || mismatches != 0)
		return 1;

	/* Succeeded: every function has its tree. */
	return 0;
}

/* Reads a script into tokens and writes them, then its syntax error if it has one (exit status 1). */
static int
tool_dump_tokens(
	const char *path,
	unsigned how)
{
	struct wb_buffer out;
	struct wb_units units;
	struct js_syntax_error error;
	int status;

	/* A dump needs a file. */
	if (path == NULL) {
		fprintf(stderr, "browser: a file to read is needed\n");
		return 2;
	}

	/* The file, as UTF-16. */
	status = tool_read(path, &units);
	if (status != 0)
		return 1;

	/* The tokens, up to the end or the syntax error. */
	wb_buffer_init(&out);
	status = js_dump_tokens(units.data, units.length, how, &out, &error);
	fwrite(wb_buffer_string(&out), 1, out.length, stdout);
	if (status == EINVAL)
		printf("SyntaxError: %s:%u:%u: %s\n", path, error.line, error.column, error.message);
	wb_buffer_release(&out);
	wb_units_release(&units);
	if (status != 0)
		return 1;

	/* Succeeded: the tokens are written. */
	return 0;
}

/*
 * Runs a script in a realm of its own with print, or writes its code;
 * reports a syntax error, what is not supported, or an uncaught exception
 * on standard error with exit status 1.
 */
static int
tool_run(
	const char *path,
	unsigned how,
	int dump_code,
	const void *stack_base)
{
	struct wb_units units;
	struct js_syntax_error error;
	struct vm_cover cover;
	struct vm_heap *heap;
	struct vm_realm *realm;
	vm_value completion;
	size_t mark;
	int exit_status;
	int status;

	/* A run needs a file. */
	if (path == NULL) {
		fprintf(stderr, "browser: a script to run is needed\n");
		return 2;
	}

	/* The file, as UTF-16. */
	status = tool_read(path, &units);
	if (status != 0)
		return 1;

	/* The heap. */
	status = vm_heap_create(&heap, TOOL_HEAP_LIMIT);
	if (status != 0) {
		fprintf(stderr, "browser: cannot make a heap: %s\n", wb_os_error_text(status));
		wb_units_release(&units);
		return 1;
	}

	/* The stack the collector scans ends at the caller's frame. */
	vm_heap_set_stack_base(heap, stack_base);

	/* The realm. */
	status = vm_realm_create(heap, &realm);
	if (status != 0) {
		fprintf(stderr, "browser: cannot make a realm: %s\n", wb_os_error_text(status));
		vm_heap_destroy(heap);
		wb_units_release(&units);
		return 1;
	}

	/* The language's built-in objects, and print. */
	status = js_install_builtins(realm);
	if (status == 0)
		status = js_define_print(realm);
	if (status == 0)
		status = tool_define_hooks(realm);
	if (status != 0) {
		fprintf(stderr, "browser: cannot make a realm: %s\n", wb_os_error_text(status));
		vm_realm_destroy(realm);
		vm_heap_destroy(heap);
		wb_units_release(&units);
		return 1;
	}

	/* The run, or the dump of the code. */
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &completion);
	if (dump_code != 0)
		status = tool_dump_code(realm, &units, how, dump_code == 2, &error);
	else
		status = tool_run_script(realm, path, &units, how, &completion, &error);

	/* The microtasks the script queued (its promises' reactions and awaits, ws074-p086). */
	if (dump_code == 0 && status == 0) {
		cover = vm_cover_task_begin(heap);
		status = vm_run_jobs_covered(cover, realm, tool_report_job, NULL, NULL);
		if (status == 0)
			status = tool_run_finalizations(cover, realm);
		vm_cover_task_end(heap, cover);
	}
	vm_pin_leave(heap, mark);

	/* The C code that pinned slots has returned. */
	vm_pin_round_end(heap);

	/* The source is no longer needed; why the script did not run to its end is said. */
	wb_units_release(&units);
	exit_status = tool_report(realm, path, status, &error);

	/* The realm and its heap are no longer needed. */
	vm_realm_destroy(realm);
	vm_heap_destroy(heap);
	if (exit_status != 0)
		return exit_status;

	/* Succeeded: the script ran to its end. */
	return 0;
}

/* Calls the cleanup functions for the targets that died, each registry's in a job of its own with its microtasks, until none waits. */
static int
tool_run_finalizations(
	struct vm_cover cover,
	struct vm_realm *realm)
{
	const struct vm_finalization *waiting;
	int status;

	/* A call may collect, and have more of them wait. */
	for (;;) {
		waiting = vm_finalization_first(realm);
		if (waiting == NULL)
			break;

		/* All of the registry's; what one throws is said, and the rest wait again. */
		status = js_finalization_run_covered(cover, realm, INT64_MAX);
		if (status == VM_THROWN) {
			tool_report_job(realm, realm->exception, NULL);
			realm->exception = VM_VALUE_UNDEFINED;
			status = 0;
		}
		if (status != 0)
			return status;

		/* The microtasks they queued. */
		status = vm_run_jobs_covered(cover, realm, tool_report_job, NULL, NULL);
		if (status != 0)
			return status;
	}

	/* Succeeded: no target that died is without its call. */
	return 0;
}

/* Runs a script file as a script of its path: its functions say where they came from. */
static int
tool_run_script(
	struct vm_realm *realm,
	const char *path,
	const struct wb_units *units,
	unsigned how,
	vm_value *completion,
	struct js_syntax_error *error)
{
	struct vm_cover cover;
	struct vm_script_source *source;
	struct vm_string *url;
	struct vm_cell *root;
	int status;

	/* The path, as the script's URL. */
	url = vm_string_from_utf8(realm->heap, path, strlen(path));
	if (url == NULL)
		return ENOMEM;
	source = vm_script_source_create(realm->heap, url, NULL, 0);
	if (source == NULL)
		return ENOMEM;

	/* The metadata, kept while the script runs. */
	root = &source->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	cover = vm_cover_task_begin(realm->heap);
	status = js_run_script_source_covered(cover, realm, units->data, units->length, how, vm_value_cell(source), completion, error);
	vm_cover_task_end(realm->heap, cover);
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* Succeeded: the script ran. */
	return 0;
}

/* Defines one native function as a global of the realm (not enumerable, like the built-ins). */
static int
tool_define_hook(
	struct vm_realm *realm,
	const char *name,
	unsigned arity,
	vm_native native)
{
	struct vm_function *function;
	vm_value key;
	int error;

	/* The native function and its key. */
	function = vm_function_create_native(realm, name, arity, native);
	if (function == NULL)
		return ENOMEM;
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* The global property. */
	error = vm_object_define(realm->heap, realm->global, key, vm_value_cell(function),
	    VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	return error;
}

/*
 * Defines the functions a heap test script uses: gc() collects, gcclearkept()
 * lets go of what the running job keeps for its weak references, gcstress(on)
 * makes every allocation collect first, heapstats() reports the heap,
 * gcverify(mode) checks the write barrier at each collection, gcmove(on)
 * has every collection move what it may, gcminorgc() runs a minor
 * collection, and gctenure(max) sets the oldest age of a young cell.  The
 * tests of the young cells use gcminor(n), a minor collection every n young
 * cells, gcpin(permille), so many young blocks of a thousand taken as
 * pinned, and gcfailpromote(n), every copy to the old cells failing from the
 * nth.  The hooks of the young cells do nothing unless VM_GC_YOUNG=eden,survivor
 * has the heap make them, in a pool of so many blocks.  The
 * tests of the just-in-time compilers' code memory use jitselftest(mode),
 * which runs a mode of its self-test, jitdetail(), what that mode counted,
 * and jitmode(), the compilers' mode in effect.  It also sets what import()
 * calls.
 */
static int
tool_define_hooks(
	struct vm_realm *realm)
{
	struct vm_function *loader;
	int error;

	/* Each hook is a global function. */
	error = tool_define_hook(realm, "gc", 0, tool_hook_gc);
	if (error == 0)
		error = tool_define_hook(realm, "gcclearkept", 0, tool_hook_clear_kept);
	if (error == 0)
		error = tool_define_hook(realm, "gcstress", 1, tool_hook_stress);
	if (error == 0)
		error = tool_define_hook(realm, "heapstats", 0, tool_hook_stats);
	if (error == 0)
		error = tool_define_hook(realm, "gcverify", 1, tool_hook_verify);
	if (error == 0)
		error = tool_define_hook(realm, "gcmove", 1, tool_hook_move);
	if (error == 0)
		error = tool_define_hook(realm, "gcminorgc", 0, tool_hook_minor);
	if (error == 0)
		error = tool_define_hook(realm, "gctenure", 1, tool_hook_tenure);
	if (error == 0)
		error = tool_define_hook(realm, "gcminor", 1, tool_hook_minor_every);
	if (error == 0)
		error = tool_define_hook(realm, "gcpin", 1, tool_hook_pin);
	if (error == 0)
		error = tool_define_hook(realm, "gcfailpromote", 1, tool_hook_fail_promote);
	if (error == 0)
		error = tool_define_hook(realm, "jitselftest", 1, tool_hook_jit_selftest);
	if (error == 0)
		error = tool_define_hook(realm, "jitdetail", 0, tool_hook_jit_detail);
	if (error == 0)
		error = tool_define_hook(realm, "jitmode", 0, tool_hook_jit_mode);
	if (error != 0)
		return error;

	/* The loader import() calls, which no name reaches. */
	loader = vm_function_create_native(realm, "import", 1, tool_import);
	if (loader == NULL)
		return ENOMEM;
	realm->import_loader = vm_value_cell(loader);

	/* Succeeded: the scripts have the hooks, and import() its loader. */
	return 0;
}

/*
 * The loader of import(specifier): a script run by the tool has no modules
 * to load, so the promise it gives is rejected, with what converting the
 * specifier to a string throws or with a TypeError.
 */
static int
tool_import(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *text;
	vm_value specifier;
	vm_value promise;
	vm_value reason;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &promise);

	/* The promise of the module. */
	*result = VM_VALUE_UNDEFINED;
	status = vm_promise_create(realm, NULL, &promise);
	if (status != 0)
		return status;

	/* The specifier as a string, which may run the script's code; then no module has that name. */
	specifier = js_argument(args, count, 0);
	status = vm_to_string(realm, specifier, &text);
	if (status == 0)
		status = vm_throw_error(realm, VM_ERROR_TYPE, "Failed to fetch dynamically imported module");
	if (status != VM_THROWN)
		return status;

	/* What was thrown is the promise's reason, not the call's. */
	reason = realm->exception;
	realm->exception = VM_VALUE_UNDEFINED;
	status = vm_promise_reject(realm, promise, reason);
	if (status != 0)
		return status;

	/* Succeeded: the rejected promise. */
	*result = promise;
	return 0;
}

/*
 * jitselftest(mode): runs a mode of the self-test of the code memory and
 * gives 0 when it passed, the stage that failed, or -1 when the mode is not
 * supported.  Mode 1 ends the process when the system works.
 */
static int
tool_hook_jit_selftest(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	unsigned mode;
	int failed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The mode, a small whole number (anything else is a mode no test has). */
	number = -1;
	if (count > 0) {
		status = vm_to_number(realm, args[0], &number);
		if (status != 0)
			return status;
	}
	mode = UINT32_MAX;
	if (number >= 0 && number <= 255 && number == (double)(unsigned)number)
		mode = (unsigned)number;

	/* The test, and what it counted for jitdetail. */
	tool_jit_detail = 0;
	failed = vm_heap_jit_selftest(realm->heap, mode, &tool_jit_detail);
	*result = vm_value_int32(failed);
	return 0;
}

/* jitdetail(): what the last jitselftest's mode counted. */
static int
tool_hook_jit_detail(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The count. */
	*result = vm_value_double((double)tool_jit_detail);
	return 0;
}

/* jitmode(): the mode of the just-in-time compilers in effect in the heap. */
static int
tool_hook_jit_mode(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The mode. */
	*result = vm_value_int32((int32_t)vm_heap_jit_mode(realm->heap));
	return 0;
}

/* gc(): collects the heap. */
static int
tool_hook_gc(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A full collection, freeing dead fixed cells when the callers above are covered. */
	cover = vm_cover_native(realm, tool_hook_gc);
	vm_heap_collect_covered(realm->heap, cover);
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* gcclearkept(): ends the running job as far as what it keeps for its weak references goes, so that the next collection may take their targets. */
static int
tool_hook_clear_kept(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A script otherwise has to end for that. */
	vm_kept_clear(realm->heap);
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/*
 * gcverify(mode): from the collection after the next, each one checks that
 * every old cell referring to a new one has its card dirty.  A true mode (or
 * 1) aborts at the first missing barrier, 2 reports each kind of one once,
 * and false stops the checks.  The result is the count of missing barriers
 * found so far.
 */
static int
tool_hook_verify(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int mode;

	UNUSED_PARAMETER(this_value);

	/* The mode. */
	mode = VM_GC_VERIFY_OFF;
	if (count > 0 && vm_to_boolean(args[0]))
		mode = VM_GC_VERIFY_ABORT;
	if (count > 0 && vm_value_is_int32(args[0]) && vm_value_as_int32(args[0]) == VM_GC_VERIFY_REPORT)
		mode = VM_GC_VERIFY_REPORT;
	vm_heap_set_verify(realm->heap, mode, 0);
	*result = vm_value_double((double)vm_heap_verify_violations(realm->heap));
	return 0;
}

/*
 * gcmove(on): while on is true, every collection moves each cell it may and
 * poisons the old places (the test of moving).  The result is how many
 * cells were moved so far.
 */
static int
tool_hook_move(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);

	/* The switch, and the count. */
	vm_heap_set_move_stress(realm->heap, count > 0 && vm_to_boolean(args[0]), 0);
	*result = vm_value_double((double)vm_heap_moved_cells(realm->heap));
	return 0;
}

/* gcminorgc(): runs a minor collection; reports how many have run. */
static int
tool_hook_minor(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The collection, and the count. */
	vm_heap_minor_collect(realm->heap);
	*result = vm_value_double((double)vm_heap_minor_collections(realm->heap));
	return 0;
}

/* Reads a hook's first argument as a whole number from 0 to most (0 without one). */
static int
tool_hook_number(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	double most,
	size_t *number)
{
	double value;
	int status;

	/* The argument, when there is one. */
	value = 0;
	if (count > 0) {
		status = vm_to_number(realm, args[0], &value);
		if (status != 0)
			return status;
	}

	/* Within the bounds (not a number is 0). */
	if (!(value >= 0))
		value = 0;
	if (value > most)
		value = most;
	*number = (size_t)value;

	/* Succeeded: the number is read. */
	return 0;
}

/* gcminor(n): a minor collection runs every n young cells (0: when Eden is full). */
static int
tool_hook_minor_every(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	size_t every;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The number. */
	status = tool_hook_number(realm, args, count, 1e9, &every);
	if (status != 0)
		return status;
	vm_heap_set_minor_every(realm->heap, every);
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* gcpin(permille): so many young blocks of a thousand are taken as pinned (0: none). */
static int
tool_hook_pin(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	size_t permille;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The number. */
	status = tool_hook_number(realm, args, count, 1000, &permille);
	if (status != 0)
		return status;
	vm_heap_set_pin_test(realm->heap, (unsigned)permille);
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* gcfailpromote(n): every copy of a young cell to the old cells fails from the nth on (0: none does). */
static int
tool_hook_fail_promote(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	size_t from;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The number. */
	status = tool_hook_number(realm, args, count, 1e9, &from);
	if (status != 0)
		return status;
	vm_heap_set_fail_promote(realm->heap, from);
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* gctenure(max): a young cell lives through at most max minor collections before it is made old. */
static int
tool_hook_tenure(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	size_t max;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The number, within the ages. */
	status = tool_hook_number(realm, args, count, 15, &max);
	if (status != 0)
		return status;
	vm_heap_set_tenure(realm->heap, (unsigned)max);
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* gcstress(on): every allocation collects first while on is true. */
static int
tool_hook_stress(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);

	/* The switch. */
	vm_heap_set_stress(realm->heap, count > 0 && vm_to_boolean(args[0]));
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* heapstats(): an object with the heap's live_bytes, live_cells, collections and large_cells. */
static int
tool_hook_stats(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const char *const names[4] = { "live_bytes", "live_cells", "collections", "large_cells" };
	struct vm_heap_stats stats;
	vm_value object;
	struct vm_cell *root;
	vm_value key;
	double values[4];
	int error;
	int index;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The counts, before the object's own cells change them. */
	vm_heap_stats(realm->heap, &stats);
	values[0] = (double)stats.live_bytes;
	values[1] = (double)stats.live_cells;
	values[2] = (double)stats.collections;
	values[3] = (double)stats.large_cells;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &object);

	/* The object, kept while its keys are made. */
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY)
		return ENOMEM;
	root = vm_value_as_cell(object);
	if (vm_heap_add_root(realm->heap, &root) != 0)
		return ENOMEM;
	error = 0;
	for (index = 0; error == 0 && index < 4; index++) {
		key = vm_key_from_ascii(realm->heap, names[index]);
		if (key == VM_VALUE_EMPTY)
			error = ENOMEM;
		else
			error = vm_object_define(realm->heap, vm_object_of(object), key, vm_value_double(values[index]), VM_PROPERTY_DEFAULT);
	}
	vm_heap_remove_root(realm->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the counts are the object's properties. */
	*result = object;
	return 0;
}

/*
 * Says on standard error why a script did not run to its end: what the
 * engine does not support yet, a syntax error, an uncaught exception, or
 * another failure.  Returns the exit status (0 when it ran).
 */
static int
tool_report(
	struct vm_realm *realm,
	const char *path,
	int status,
	const struct js_syntax_error *error)
{
	struct wb_buffer text;
	int described;

	/* A script that ran to its end. */
	if (status == 0)
		return 0;

	/* A syntax the engine does not support yet, or a syntax error. */
	if (status == EINVAL) {
		if (error->unsupported)
			fprintf(stderr, "browser: %s:%u:%u: %s\n", path, error->line, error->column, error->message);
		else
			fprintf(stderr, "SyntaxError: %s:%u:%u: %s\n", path, error->line, error->column, error->message);
		return 1;
	}

	/* An uncaught exception, described when it can be. */
	if (status == VM_THROWN) {
		wb_buffer_init(&text);
		described = js_exception_text(realm, realm->exception, &text);
		if (described == 0)
			fprintf(stderr, "Uncaught %s\n", wb_buffer_string(&text));
		wb_buffer_release(&text);
		return 1;
	}

	/* Any other failure. */
	fprintf(stderr, "browser: cannot run %s: %s\n", path, wb_os_error_text(status));
	return 1;
}

/* Says on standard error what a microtask threw, or a promise rejected with while nothing handled it. */
static void
tool_report_job(
	struct vm_realm *realm,
	vm_value exception,
	void *context)
{
	struct wb_buffer text;
	int described;

	UNUSED_PARAMETER(context);

	/* The exception's text, as a browser's console writes an uncaught one. */
	wb_buffer_init(&text);
	described = js_exception_text(realm, exception, &text);
	if (described == 0 && realm->reporting_rejection)
		fprintf(stderr, "Uncaught (in promise) %s\n", wb_buffer_string(&text));
	else if (described == 0)
		fprintf(stderr, "Uncaught %s\n", wb_buffer_string(&text));
	wb_buffer_release(&text);
}

/* Compiles a script and writes its code units (the program's, then each function's inside it). */
static int
tool_dump_code(
	struct vm_realm *realm,
	const struct wb_units *units,
	unsigned how,
	int full,
	struct js_syntax_error *error)
{
	struct js_program program;
	vm_value function;
	struct vm_cell *root;
	struct wb_buffer out;
	struct vm_function *made;
	size_t mark;
	int lazy_mode;
	int status;

	/* The tree, without the bodies of stubs when the dump is to go through them (--lazy-all). */
	lazy_mode = js_lazy_mode();
	if (lazy_mode == JS_LAZY_MODE_ALL)
		how |= JS_PARSE_OUTLINE;
	status = js_parse(units->data, units->length, how, &program, error);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &function);

	/* The code, after which the tree is no longer needed. */
	status = js_compile(realm, &program, &made, error);
	if (status == 0)
		function = vm_value_cell(made);
	js_program_release(&program);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* With stubs, each is compiled before the code is written (the function is kept meanwhile). */
	if (js_lazy_mode() == JS_LAZY_MODE_ALL) {
		root = &vm_function_now(vm_function_of(function))->object.cell;
		status = vm_heap_add_root(realm->heap, &root);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = js_lazy_compile_all(realm, vm_function_of(function)->code);
		vm_heap_remove_root(realm->heap, &root);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The units as text, written when they could be made. */
	wb_buffer_init(&out);
	if (full)
		status = vm_code_dump_full(vm_function_of(function)->code, &out);
	else
		status = tool_dump_unit(vm_function_of(function)->code, &out);
	if (status == 0)
		fwrite(wb_buffer_string(&out), 1, out.length, stdout);
	wb_buffer_release(&out);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the code is written. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Writes a code unit, then the code units among its constants. */
static int
tool_dump_unit(
	const struct vm_code *code,
	struct wb_buffer *out)
{
	struct vm_cell *cell;
	uint32_t index;
	int is_cell;
	int status;

	/* The unit's heading. */
	status = wb_buffer_append_string(out, "\n== ");
	if (status != 0)
		return status;

	/* Its name. */
	status = vm_string_to_utf8(code->name, out);
	if (status != 0)
		return status;

	/* The end of the heading. */
	status = wb_buffer_append_string(out, "\n");
	if (status != 0)
		return status;

	/* Its instructions. */
	status = vm_code_dump(code, out);
	if (status != 0)
		return status;

	/* The functions made inside it. */
	for (index = 0; index < code->constant_count; index++) {
		/* A constant that is not a code unit is passed by. */
		is_cell = vm_value_is_cell(code->constants[index]);
		if (!is_cell)
			continue;
		cell = vm_value_as_cell(code->constants[index]);
		if (cell->type != &vm_code_type)
			continue;

		/* The unit, and those inside it. */
		status = tool_dump_unit((const struct vm_code *)cell, out);
		if (status != 0)
			return status;
	}

	/* Succeeded: the units are written. */
	return 0;
}

/* Reads a script file as UTF-16; says why on standard error when it cannot. */
static int
tool_read(
	const char *path,
	struct wb_units *units)
{
	struct wb_buffer bytes;
	int status;

	/* The bytes. */
	wb_buffer_init(&bytes);
	wb_units_init(units);
	status = wb_file_read(path, &bytes);

	/* Their UTF-16. */
	if (status == 0)
		status = wb_utf8_to_units((const unsigned char *)bytes.data, bytes.length, units);
	wb_buffer_release(&bytes);
	if (status != 0) {
		fprintf(stderr, "browser: cannot read %s: %s\n", path, wb_os_error_text(status));
		wb_units_release(units);
		return status;
	}

	/* Succeeded: the script's characters. */
	return 0;
}
