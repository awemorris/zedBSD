/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the runtime entry table, the ABI mark and the
 * synchronization builders: thread number, barrier, flush, single, the end
 * of worksharing and critical.
 *
 * Each builder is run on a hand-made function; the IR text is compared with
 * the expected text and ir_verify accepts it, and the interpreter runs it.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. Each builder emits a call of the right runtime entry with the table's
 *    types, and sets omp_runtime_used.
 * 2. om_flush emits a seq_cst fence and no call.
 * 3. om_ws_end with and without nowait: the flag argument 1 and 0.
 * 4. om_critical_enter and om_critical_exit for a name, the same name
 *    again, another name and no name: one cache object and one name object
 *    per name, a null name pointer for the unnamed critical.
 * 5. Each builder called with no current block (after a return): a new
 *    block is made first and ir_verify accepts the function.
 * 6. om_rt_abi_mark: one internal kept object referring to __zomp_abi_v1,
 *    made once; the interpreter starts a program that has it.
 * 7. The constants against the runtime's zomp.h (included here): each
 *    OM_SCHED_* equals the ZOMP_SCHED_* of the same name (the five kinds,
 *    KIND_MASK, MONOTONIC, NONMONOTONIC, ORDERED); OM_WS_NOWAIT equals
 *    ZOMP_WS_NOWAIT; OM_FORK_SERIAL equals ZOMP_FORK_SERIAL;
 *    IR_OMP_F_PROC_BIND_SHIFT and IR_OMP_F_PROC_BIND_MASK equal
 *    ZOMP_FORK_PROC_BIND_SHIFT and ZOMP_FORK_PROC_BIND_MASK; and no
 *    IR_OMP_F_* bit is inside 0xff (the bits of the fork flags below the
 *    proc_bind field).
 */

#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"
#include "../zomp/zomp.h"

/* Stands for the target's pointer type in the table of expected types. */
#define T_PTR ((enum ir_type)99)

/* The most arguments of a runtime entry. */
#define MAX_ARGS 4

/* The kinds of internal error a child process is made to reach. */
enum abort_case {
	ABORT_UNKNOWN_ENTRY_SYMBOL,
	ABORT_UNKNOWN_ENTRY_CALL,
	ABORT_TOO_MANY_ARGS,
	ABORT_TOO_FEW_ARGS,
	ABORT_NULL_ARGS,
	ABORT_EXIT_WITHOUT_ENTER,
	ABORT_EXIT_OTHER_NAME,
	ABORT_EXIT_UNNAMED_ONLY_NAMED
};

/*
 * A module with one function $f and a builder in its entry block, and the
 * memory stream the diagnostics go to.
 */
struct fixture {
	struct zc_diag diag;
	FILE *log;
	char *log_text;
	size_t log_size;
	struct ir_module module;
	struct ir_func *func;
	struct ir_builder builder;
};

/*
 * One row of the expected table of runtime entries, copied by hand from the
 * prototypes of the runtime's zomp.h.
 */
struct expected_entry {
	const char *name;
	enum ir_type ret_type;
	enum ir_ext ret_ext;
	unsigned arg_count;
	enum ir_type type[MAX_ARGS];
	enum ir_ext ext[MAX_ARGS];
};

/*
 * The runtime entries in the order of enum om_rt_entry.  A pointer is T_PTR;
 * int32_t and int are I32 with sign extension, uint32_t I32 with zero
 * extension, uint64_t I64 with none.
 */
static const struct expected_entry expected_table[OM_RT_COUNT] = {
	/* void __zomp_fork(zomp_body_fn body, void *ctx, int32_t num_threads, uint32_t flags) */
	{ "__zomp_fork", IR_VOID, IR_EXT_NONE, 4,
	  { T_PTR, T_PTR, IR_I32, IR_I32 },
	  { IR_EXT_NONE, IR_EXT_NONE, IR_EXT_SIGN, IR_EXT_ZERO } },
	/* int32_t __zomp_thread_num(void) */
	{ "__zomp_thread_num", IR_I32, IR_EXT_SIGN, 0, { IR_VOID }, { IR_EXT_NONE } },
	/* int32_t __zomp_team_size(void) */
	{ "__zomp_team_size", IR_I32, IR_EXT_SIGN, 0, { IR_VOID }, { IR_EXT_NONE } },
	/* void __zomp_barrier(void) */
	{ "__zomp_barrier", IR_VOID, IR_EXT_NONE, 0, { IR_VOID }, { IR_EXT_NONE } },
	/* void __zomp_ws_loop(uint64_t count, uint32_t schedule, uint64_t chunk) */
	{ "__zomp_ws_loop", IR_VOID, IR_EXT_NONE, 3,
	  { IR_I64, IR_I32, IR_I64 },
	  { IR_EXT_NONE, IR_EXT_ZERO, IR_EXT_NONE } },
	/* int __zomp_ws_next(uint64_t *begin, uint64_t *end) */
	{ "__zomp_ws_next", IR_I32, IR_EXT_SIGN, 2,
	  { T_PTR, T_PTR },
	  { IR_EXT_NONE, IR_EXT_NONE } },
	/* int32_t __zomp_ws_single(void) */
	{ "__zomp_ws_single", IR_I32, IR_EXT_SIGN, 0, { IR_VOID }, { IR_EXT_NONE } },
	/* void __zomp_ws_end(uint32_t flags) */
	{ "__zomp_ws_end", IR_VOID, IR_EXT_NONE, 1, { IR_I32 }, { IR_EXT_ZERO } },
	/* void __zomp_ordered_enter(uint64_t i) */
	{ "__zomp_ordered_enter", IR_VOID, IR_EXT_NONE, 1, { IR_I64 }, { IR_EXT_NONE } },
	/* void __zomp_ordered_exit(uint64_t i) */
	{ "__zomp_ordered_exit", IR_VOID, IR_EXT_NONE, 1, { IR_I64 }, { IR_EXT_NONE } },
	/* void __zomp_ordered_skip(uint64_t i) */
	{ "__zomp_ordered_skip", IR_VOID, IR_EXT_NONE, 1, { IR_I64 }, { IR_EXT_NONE } },
	/* void *__zomp_copyprivate(void *own, int32_t executed) */
	{ "__zomp_copyprivate", T_PTR, IR_EXT_NONE, 2,
	  { T_PTR, IR_I32 },
	  { IR_EXT_NONE, IR_EXT_SIGN } },
	/* void __zomp_critical_enter(void **cache, const char *name) */
	{ "__zomp_critical_enter", IR_VOID, IR_EXT_NONE, 2,
	  { T_PTR, T_PTR },
	  { IR_EXT_NONE, IR_EXT_NONE } },
	/* void __zomp_critical_exit(void **cache) */
	{ "__zomp_critical_exit", IR_VOID, IR_EXT_NONE, 1, { T_PTR }, { IR_EXT_NONE } },
	/* void __zomp_reduce_enter(void) */
	{ "__zomp_reduce_enter", IR_VOID, IR_EXT_NONE, 0, { IR_VOID }, { IR_EXT_NONE } },
	/* void __zomp_reduce_exit(void) */
	{ "__zomp_reduce_exit", IR_VOID, IR_EXT_NONE, 0, { IR_VOID }, { IR_EXT_NONE } },
	/* void __zomp_atomic_enter(void) */
	{ "__zomp_atomic_enter", IR_VOID, IR_EXT_NONE, 0, { IR_VOID }, { IR_EXT_NONE } },
	/* void __zomp_atomic_exit(void) */
	{ "__zomp_atomic_exit", IR_VOID, IR_EXT_NONE, 0, { IR_VOID }, { IR_EXT_NONE } }
};

/* Static functions. */
static void fixture_open_module(struct fixture *f, const struct zc_target *target);
static void fixture_open(struct fixture *f, const struct zc_target *target, enum ir_type ret_type);
static void fixture_close(struct fixture *f);
static void fixture_ret(struct fixture *f, struct ir_operand value);
static void expect_text(struct fixture *f, const char *expected);
static void expect_verified(struct fixture *f);
static enum ir_type resolve(enum ir_type type, enum ir_type pointer);
static void check_table_on(const struct zc_target *target, enum ir_type pointer);
static int child_aborts(enum abort_case which, const char *message);
static const struct ir_symbol *find_symbol(const struct fixture *f, const char *name);
static void append_typed(char *out, size_t size, const char *type, const char *text);
static void check_critical_on(const struct zc_target *target, unsigned pointer_size);
static void run_main(struct ir_module *module, int expected_exit, unsigned omp_team);
static void make_single_program(struct ir_module *module, int mark);

/*
 * Opens a module for target, with no function, and the memory stream the
 * diagnostics go to.
 */
static void
fixture_open_module(
	struct fixture *f,
	const struct zc_target *target)
{
	/* The diagnostics go to memory. */
	f->log_text = NULL;
	f->log_size = 0;
	f->log = open_memstream(&f->log_text, &f->log_size);
	CHECK(f->log != NULL);
	zc_diag_init(&f->diag, "test_om_sync", f->log);
	ir_module_init(&f->module, target, &f->diag);
}

/*
 * Opens a module for target with a function $f returning ret_type and a
 * builder in its entry block.
 */
static void
fixture_open(
	struct fixture *f,
	const struct zc_target *target,
	enum ir_type ret_type)
{
	struct ir_block *entry;
	uint32_t symbol;

	/* The module, then the function and its entry block. */
	fixture_open_module(f, target);
	symbol = ir_symbol_get(&f->module, "f", IR_SYM_FUNCTION);
	f->func = ir_func_new(&f->module, symbol, ret_type, NULL, 0);
	ir_builder_init(&f->builder, &f->module, f->func);
	entry = ir_block_new(f->func);
	ir_builder_set_block(&f->builder, entry);
}

/*
 * Frees what fixture_open made.
 */
static void
fixture_close(
	struct fixture *f)
{
	ir_module_free(&f->module);
	fclose(f->log);
	free(f->log_text);
}

/*
 * Ends the function with a return of value (ir_opd_none for void).
 */
static void
fixture_ret(
	struct fixture *f,
	struct ir_operand value)
{
	ir_emit_ret(&f->builder, value);
}

/*
 * Checks that the text of $f is the expected one.
 */
static void
expect_text(
	struct fixture *f,
	const char *expected)
{
	struct zc_buf out;
	unsigned long before;

	before = check_failures;
	zc_buf_init(&out);
	ir_print_func(&f->module, f->func, &out);
	zc_buf_putc(&out, '\0');
	CHECK_STR((const char *)out.data, expected);
	if (check_failures != before)
		printf("  actual text:\n%s\n", (const char *)out.data);

	zc_buf_free(&out);
}

/*
 * Checks that the module passes ir_verify.
 */
static void
expect_verified(
	struct fixture *f)
{
	int status;

	status = ir_verify(&f->module, &f->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		fflush(f->log);
		printf("  diagnostics: %s\n", f->log_text);
	}
}

/*
 * Returns the expected type with the placeholder for a pointer replaced.
 */
static enum ir_type
resolve(
	enum ir_type type,
	enum ir_type pointer)
{
	if (type == T_PTR)
		return pointer;

	return type;
}

/*
 * Returns the symbol named name in the module of f, or NULL.
 */
static const struct ir_symbol *
find_symbol(
	const struct fixture *f,
	const char *name)
{
	uint32_t number;

	number = ir_symbol_find(&f->module, name);
	if (number == IR_NONE)
		return NULL;

	return ir_symbol_at(&f->module, number);
}

/*
 * Calls every entry twice and checks each call against the expected table
 * (cases 1a and 1b): the callee, the types and extensions of the result and
 * the arguments, the one symbol per name and omp_runtime_used.
 */
static void
check_table_on(
	const struct zc_target *target,
	enum ir_type pointer)
{
	struct fixture f;
	struct ir_operand args[MAX_ARGS];
	const struct expected_entry *entry;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_call *call;
	const struct ir_symbol *symbol;
	unsigned round;
	unsigned entry_number;
	unsigned position;
	unsigned arg;
	unsigned found;
	uint32_t index;
	ir_vreg result;

	fixture_open(&f, target, IR_VOID);
	CHECK_I64(f.module.omp_runtime_used, 0);

	/* Every entry twice, with immediate arguments. */
	for (round = 0;
	     round < 2;
	     round++) {
		for (entry_number = 0;
		     entry_number < (unsigned)OM_RT_COUNT;
		     entry_number++) {
			entry = &expected_table[entry_number];
			for (arg = 0;
			     arg < MAX_ARGS;
			     arg++)
				args[arg] = ir_opd_imm(arg + 1);

			result = om_rt_call(&f.builder, (enum om_rt_entry)entry_number, args, entry->arg_count);

			/* A void entry has no result register, any other one has. */
			if (resolve(entry->ret_type, pointer) == IR_VOID)
				CHECK_U64(result, 0);
			else
				CHECK(result != 0);
		}
	}

	CHECK_I64(f.module.omp_runtime_used, 1);
	fixture_ret(&f, ir_opd_none());

	/* Each call is the entry's, with the types of the table. */
	block = ir_block_at(f.func, 0);
	CHECK_U64(ir_inst_count(block), 2 * (unsigned)OM_RT_COUNT + 1);
	for (position = 0;
	     position < 2 * (unsigned)OM_RT_COUNT && position < ir_inst_count(block);
	     position++) {
		entry = &expected_table[position % (unsigned)OM_RT_COUNT];
		inst = ir_inst_at(block, position);
		CHECK_I64(inst->op, IR_CALL);
		call = inst->call;
		if (inst->op != IR_CALL || call == NULL)
			continue;

		CHECK_I64(call->callee.kind, IR_OPD_GLOBAL);
		symbol = ir_symbol_at(&f.module, call->callee.u.global.symbol);
		CHECK_STR(symbol->name, entry->name);
		CHECK_I64(symbol->kind, IR_SYM_FUNCTION);
		CHECK_I64(symbol->linkage, IR_LINK_EXTERNAL);
		CHECK_I64(symbol->defined, 0);
		CHECK_U64(call->arg_count, entry->arg_count);
		CHECK_U64(call->fixed_count, entry->arg_count);
		CHECK_I64(call->variadic, 0);
		CHECK_I64(call->unprototyped, 0);
		CHECK_I64(call->ret_type, resolve(entry->ret_type, pointer));
		CHECK_I64(call->ret_ext, entry->ret_ext);
		if (call->arg_count != entry->arg_count)
			continue;

		for (arg = 0;
		     arg < entry->arg_count;
		     arg++) {
			CHECK_I64(call->args[arg].type, resolve(entry->type[arg], pointer));
			CHECK_I64(call->args[arg].ext, entry->ext[arg]);
			CHECK_I64(call->args[arg].value.kind, IR_OPD_IMM);
			CHECK_U64(call->args[arg].value.u.imm, arg + 1);
		}
	}

	/* One symbol for each name, though it was called twice. */
	for (entry_number = 0;
	     entry_number < (unsigned)OM_RT_COUNT;
	     entry_number++) {
		found = 0;
		for (index = 0;
		     index < ir_symbol_count(&f.module);
		     index++)
			if (strcmp(ir_symbol_at(&f.module, index)->name, expected_table[entry_number].name) == 0)
				found++;

		CHECK_U64(found, 1);
	}

	/* The symbol of om_rt_symbol is the callee of the call of the same entry. */
	CHECK_U64(om_rt_symbol(&f.module, OM_RT_BARRIER), ir_symbol_find(&f.module, "__zomp_barrier"));

	fixture_close(&f);
}

/*
 * Runs an internal error in a child process; returns 1 when the child ended
 * by SIGABRT and its message holds the part.
 */
static int
child_aborts(
	enum abort_case which,
	const char *message)
{
	struct fixture f;
	struct ir_operand args[3];
	char text[512];
	pid_t child;
	pid_t waited;
	ssize_t count;
	size_t used;
	int status;
	int pipe_fds[2];

	/* The child's message is read through a pipe; its core dump is not wanted. */
	fflush(NULL);
	if (pipe(pipe_fds) != 0)
		return 0;

	child = fork();
	if (child < 0)
		return 0;

	if (child == 0) {
		check_child_no_core();
		close(pipe_fds[0]);
		dup2(pipe_fds[1], 2);

		fixture_open(&f, &zc_target_x86_64, IR_VOID);
		args[0] = ir_opd_imm(0);
		args[1] = ir_opd_imm(0);
		args[2] = ir_opd_imm(0);
		switch (which) {
		case ABORT_UNKNOWN_ENTRY_SYMBOL:
			om_rt_symbol(&f.module, OM_RT_COUNT);
			break;
		case ABORT_UNKNOWN_ENTRY_CALL:
			om_rt_call(&f.builder, OM_RT_COUNT, NULL, 0);
			break;
		case ABORT_TOO_MANY_ARGS:
			om_rt_call(&f.builder, OM_RT_BARRIER, args, 1);
			break;
		case ABORT_TOO_FEW_ARGS:
			om_rt_call(&f.builder, OM_RT_FORK, args, 3);
			break;
		case ABORT_NULL_ARGS:
			om_rt_call(&f.builder, OM_RT_WS_END, NULL, 1);
			break;
		case ABORT_EXIT_WITHOUT_ENTER:
			om_critical_exit(&f.builder, "zz");
			break;
		case ABORT_EXIT_OTHER_NAME:
			om_critical_enter(&f.builder, "a");
			om_critical_exit(&f.builder, "b");
			break;
		case ABORT_EXIT_UNNAMED_ONLY_NAMED:
			om_critical_enter(&f.builder, "a");
			om_critical_exit(&f.builder, NULL);
			break;
		}

		/* Reaching here means no internal error was raised. */
		_exit(0);
	}

	/* Reads what the child said, then waits for it. */
	close(pipe_fds[1]);
	used = 0;
	while (used + 1 < sizeof(text)) {
		count = read(pipe_fds[0], text + used, sizeof(text) - 1 - used);
		if (count <= 0)
			break;

		used += (size_t)count;
	}

	text[used] = '\0';
	close(pipe_fds[0]);
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return 0;

	/* Only an abort with that message counts. */
	return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT && strstr(text, message) != NULL;
}

/*
 * Appends text to out with every "%T" replaced by type.
 */
static void
append_typed(
	char *out,
	size_t size,
	const char *type,
	const char *text)
{
	size_t used;

	/* Copies the text, putting the type where the mark is. */
	used = strlen(out);
	while (*text != '\0') {
		if (text[0] == '%' && text[1] == 'T') {
			CHECK(used + strlen(type) + 1 <= size);
			if (used + strlen(type) + 1 > size)
				return;

			strcpy(out + used, type);
			used += strlen(type);
			text += 2;
		} else {
			CHECK(used + 2 <= size);
			if (used + 2 > size)
				return;

			out[used++] = *text++;
			out[used] = '\0';
		}
	}
}

/*
 * Checks the objects and the text of the critical builders on a target
 * (cases 4a and 4b): the order of meeting names gives the numbers, a name
 * met again shares the cache, the unnamed critical has a cache and no
 * string.
 */
static void
check_critical_on(
	const struct zc_target *target,
	unsigned pointer_size)
{
	static const char *const object_names[5] = {
		"__zomp_critc.0", "__zomp_critn.0", "__zomp_critc.1",
		"__zomp_critn.1", "__zomp_critc.2"
	};
	struct fixture f;
	const struct ir_symbol *symbol;
	const struct ir_symbol *object;
	unsigned found;
	uint32_t index;
	char expected[1024];
	const char *type;

	fixture_open(&f, target, IR_VOID);
	om_critical_enter(&f.builder, "a");
	om_critical_exit(&f.builder, "a");
	om_critical_enter(&f.builder, "a");
	om_critical_enter(&f.builder, "b");
	om_critical_enter(&f.builder, NULL);
	om_critical_enter(&f.builder, NULL);
	fixture_ret(&f, ir_opd_none());

	/*
	 * Expected from the builders' description: names are numbered in the
	 * order they are first met; the second "a" and the second unnamed
	 * critical use the caches of the first; the unnamed one passes a
	 * null pointer for the name.
	 */
	type = pointer_size == 8 ? "i64" : "i32";
	expected[0] = '\0';
	append_typed(expected, sizeof(expected), type,
		"func $f global () -> void {\n"
		"b0:\n"
		"  v1 = globaladdr $__zomp_critc.0\n"
		"  v2 = globaladdr $__zomp_critn.0\n"
		"  call.void $__zomp_critical_enter(%T v1, %T v2)\n"
		"  v3 = globaladdr $__zomp_critc.0\n"
		"  call.void $__zomp_critical_exit(%T v3)\n"
		"  v4 = globaladdr $__zomp_critc.0\n"
		"  v5 = globaladdr $__zomp_critn.0\n"
		"  call.void $__zomp_critical_enter(%T v4, %T v5)\n");
	append_typed(expected, sizeof(expected), type,
		"  v6 = globaladdr $__zomp_critc.1\n"
		"  v7 = globaladdr $__zomp_critn.1\n"
		"  call.void $__zomp_critical_enter(%T v6, %T v7)\n"
		"  v8 = globaladdr $__zomp_critc.2\n"
		"  call.void $__zomp_critical_enter(%T v8, %T 0)\n"
		"  v9 = globaladdr $__zomp_critc.2\n"
		"  call.void $__zomp_critical_enter(%T v9, %T 0)\n"
		"  ret\n"
		"}\n");
	expect_text(&f, expected);
	expect_verified(&f);

	/* The objects of the module are exactly the five, in this order. */
	found = 0;
	for (index = 0;
	     index < ir_symbol_count(&f.module);
	     index++) {
		symbol = ir_symbol_at(&f.module, index);
		if (symbol->kind != IR_SYM_OBJECT)
			continue;

		if (found < 5)
			CHECK_STR(symbol->name, object_names[found]);

		found++;
	}

	CHECK_U64(found, 5);
	CHECK(find_symbol(&f, "__zomp_critn.2") == NULL);

	/* A cache is internal, pointer sized, zero filled and written by the runtime. */
	object = find_symbol(&f, "__zomp_critc.0");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_I64(object->linkage, IR_LINK_INTERNAL);
		CHECK_U64(object->size, pointer_size);
		CHECK_U64(object->align, pointer_size);
		CHECK_I64(object->read_only, 0);
		CHECK_I64(object->string_literal, 0);
		CHECK_I64(object->discardable, 0);
		CHECK_I64(object->defined, 1);
		CHECK(object->data != NULL);
		if (object->data != NULL) {
			CHECK_U64(object->data->bytes.length, 0);
			CHECK_U64(object->data->relocs.count, 0);
		}
	}

	object = find_symbol(&f, "__zomp_critc.1");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_I64(object->linkage, IR_LINK_INTERNAL);
		CHECK_U64(object->size, pointer_size);
		CHECK_I64(object->read_only, 0);
		CHECK_I64(object->discardable, 0);
	}

	object = find_symbol(&f, "__zomp_critc.2");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_I64(object->linkage, IR_LINK_INTERNAL);
		CHECK_U64(object->size, pointer_size);
		CHECK_U64(object->align, pointer_size);
		CHECK_I64(object->read_only, 0);
		CHECK_I64(object->discardable, 0);
	}

	/* A name is an internal read-only string with its NUL. */
	object = find_symbol(&f, "__zomp_critn.0");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_I64(object->linkage, IR_LINK_INTERNAL);
		CHECK_I64(object->read_only, 1);
		CHECK_I64(object->string_literal, 1);
		CHECK_U64(object->size, 2);
		CHECK_U64(object->align, 1);
		CHECK_I64(object->discardable, 0);
		CHECK(object->data != NULL);
		if (object->data != NULL) {
			CHECK_U64(object->data->bytes.length, 2);
			if (object->data->bytes.length == 2)
				CHECK_MEM(object->data->bytes.data, "a", 2);
		}
	}

	object = find_symbol(&f, "__zomp_critn.1");
	CHECK(object != NULL);
	if (object != NULL) {
		CHECK_I64(object->read_only, 1);
		CHECK_I64(object->string_literal, 1);
		CHECK_U64(object->size, 2);
		CHECK_U64(object->align, 1);
		CHECK(object->data != NULL);
		if (object->data != NULL && object->data->bytes.length == 2)
			CHECK_MEM(object->data->bytes.data, "b", 2);
	}

	fixture_close(&f);
}

/*
 * Runs main of a module in the interpreter and checks that it exits with
 * the expected value.
 */
static void
run_main(
	struct ir_module *module,
	int expected_exit,
	unsigned omp_team)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	int status;
	int ran;

	/* The module is well formed. */
	status = ir_verify(module, module->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* Runs it. */
	ir_interp_options_init(&options);
	options.omp_team = omp_team;
	memset(&result, 0, sizeof(result));
	zc_buf_init(&result.output);
	ran = ir_interp_run(module, &options, &result);
	CHECK_I64(ran, 0);
	if (ran == 0) {
		CHECK_I64(result.status, IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, expected_exit);
		if (result.status != IR_INTERP_EXIT || result.exit_code != expected_exit)
			printf("  status: %d message: %s\n", (int)result.status, result.message);
	}

	ir_interp_result_free(&result);
}

/*
 * Makes main of a module: thread number + single * 10 after the other
 * builders ran in a straight line.  With mark the ABI mark is added too.
 */
static void
make_single_program(
	struct ir_module *module,
	int mark)
{
	struct ir_builder b;
	struct ir_func *func;
	uint32_t symbol;
	ir_vreg thread;
	ir_vreg single;
	ir_vreg scaled;
	ir_vreg sum;

	symbol = ir_symbol_get(module, "main", IR_SYM_FUNCTION);
	func = ir_func_new(module, symbol, IR_I32, NULL, 0);
	ir_builder_init(&b, module, func);
	ir_builder_set_block(&b, ir_block_new(func));

	/* The builders in a row, outside any fork. */
	thread = om_thread_num(&b);
	single = om_single_begin(&b);
	om_barrier(&b);
	om_flush(&b);
	om_ws_end(&b, 0);
	om_critical_enter(&b, NULL);
	om_critical_exit(&b, NULL);
	om_critical_enter(&b, "name");
	om_critical_exit(&b, "name");

	/* thread + single * 10 */
	scaled = ir_emit_binary(&b, IR_MUL, IR_I32, ir_opd_vreg(single), ir_opd_imm(10));
	sum = ir_emit_binary(&b, IR_ADD, IR_I32, ir_opd_vreg(thread), ir_opd_vreg(scaled));
	ir_emit_ret(&b, ir_opd_vreg(sum));
	if (mark)
		om_rt_abi_mark(module);
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	struct fixture f;
	struct ir_func *body;
	struct ir_builder b2;
	struct ir_operand args[4];
	const struct ir_symbol *symbol;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_data_reloc *reloc;
	uint32_t number;
	uint32_t slot;
	uint32_t body_symbol;
	ir_vreg v;
	ir_vreg address;
	ir_vreg total_thread;
	ir_vreg total_single;
	ir_vreg scaled;
	unsigned index;
	int status;

	/*
	 * Case 1a and 1b: every entry of the table, on a target with 8-byte
	 * pointers and on one with 4-byte pointers.
	 */
	check_table_on(&zc_target_x86_64, IR_I64);
	check_table_on(&zc_target_i386, IR_I32);

	/*
	 * Case 1c.  Expected from the runtime's prototypes: the thread number
	 * and the single entry return int32_t; the barrier and the end of
	 * worksharing return nothing; the end takes a uint32_t flag.
	 */
	fixture_open(&f, &zc_target_x86_64, IR_I32);
	v = om_thread_num(&f.builder);
	CHECK_U64(v, 1);
	fixture_ret(&f, ir_opd_vreg(v));
	expect_text(&f,
		"func $f global () -> i32 {\n"
		"b0:\n"
		"  v1 = call.i32 $__zomp_thread_num()\n"
		"  ret v1\n"
		"}\n");
	expect_verified(&f);
	fixture_close(&f);

	fixture_open(&f, &zc_target_x86_64, IR_I32);
	v = om_single_begin(&f.builder);
	fixture_ret(&f, ir_opd_vreg(v));
	expect_text(&f,
		"func $f global () -> i32 {\n"
		"b0:\n"
		"  v1 = call.i32 $__zomp_ws_single()\n"
		"  ret v1\n"
		"}\n");
	expect_verified(&f);
	fixture_close(&f);

	fixture_open(&f, &zc_target_x86_64, IR_VOID);
	om_barrier(&f.builder);
	om_ws_end(&f.builder, 0);
	fixture_ret(&f, ir_opd_none());
	expect_text(&f,
		"func $f global () -> void {\n"
		"b0:\n"
		"  call.void $__zomp_barrier()\n"
		"  call.void $__zomp_ws_end(i32 0)\n"
		"  ret\n"
		"}\n");
	expect_verified(&f);
	fixture_close(&f);

	/* An unnamed critical: the cache's address and a null pointer. */
	fixture_open(&f, &zc_target_x86_64, IR_VOID);
	om_critical_enter(&f.builder, NULL);
	om_critical_exit(&f.builder, NULL);
	fixture_ret(&f, ir_opd_none());
	expect_text(&f,
		"func $f global () -> void {\n"
		"b0:\n"
		"  v1 = globaladdr $__zomp_critc.0\n"
		"  call.void $__zomp_critical_enter(i64 v1, i64 0)\n"
		"  v2 = globaladdr $__zomp_critc.0\n"
		"  call.void $__zomp_critical_exit(i64 v2)\n"
		"  ret\n"
		"}\n");
	expect_verified(&f);
	fixture_close(&f);

	/*
	 * Case 1d: a wrong number of arguments, an entry outside the table and
	 * a missing argument array are internal errors.
	 */
	CHECK(child_aborts(ABORT_UNKNOWN_ENTRY_SYMBOL, "unknown OpenMP runtime entry"));
	CHECK(child_aborts(ABORT_UNKNOWN_ENTRY_CALL, "unknown OpenMP runtime entry"));
	CHECK(child_aborts(ABORT_TOO_MANY_ARGS, "wrong number of arguments"));
	CHECK(child_aborts(ABORT_TOO_FEW_ARGS, "wrong number of arguments"));
	CHECK(child_aborts(ABORT_NULL_ARGS, "wrong number of arguments"));

	/*
	 * Case 2.  Expected from [OMP52] 15.8.5 (printed page 313): a flush
	 * without a list orders every memory access; the fence is the one
	 * instruction, no call and so the runtime is not used.
	 */
	fixture_open(&f, &zc_target_x86_64, IR_VOID);
	om_flush(&f.builder);
	fixture_ret(&f, ir_opd_none());
	block = ir_block_at(f.func, 0);
	CHECK_U64(ir_inst_count(block), 2);
	inst = ir_inst_at(block, 0);
	CHECK_I64(inst->op, IR_FENCE);
	CHECK_I64(inst->order, IR_ORDER_SEQ_CST);
	CHECK_I64(inst->flags & IR_FLAG_SIGNAL_FENCE, 0);
	CHECK_I64(f.module.omp_runtime_used, 0);
	expect_text(&f,
		"func $f global () -> void {\n"
		"b0:\n"
		"  fence seq_cst\n"
		"  ret\n"
		"}\n");
	expect_verified(&f);
	fixture_close(&f);

	/*
	 * Case 3.  Expected from the runtime's ABI: the nowait flag is bit 0
	 * of the flags argument of the end of worksharing.
	 */
	fixture_open(&f, &zc_target_x86_64, IR_VOID);
	om_ws_end(&f.builder, 1);
	om_ws_end(&f.builder, 0);
	om_ws_end(&f.builder, 5);
	fixture_ret(&f, ir_opd_none());
	block = ir_block_at(f.func, 0);
	CHECK_U64(ir_inst_count(block), 4);
	CHECK_U64(ir_inst_at(block, 0)->call->args[0].value.u.imm, 1);
	CHECK_U64(ir_inst_at(block, 1)->call->args[0].value.u.imm, 0);
	CHECK_U64(ir_inst_at(block, 2)->call->args[0].value.u.imm, 1);
	expect_text(&f,
		"func $f global () -> void {\n"
		"b0:\n"
		"  call.void $__zomp_ws_end(i32 1)\n"
		"  call.void $__zomp_ws_end(i32 0)\n"
		"  call.void $__zomp_ws_end(i32 1)\n"
		"  ret\n"
		"}\n");
	fixture_close(&f);

	/* Case 4a and 4b: names, caches and strings, on both pointer sizes. */
	check_critical_on(&zc_target_x86_64, 8);
	check_critical_on(&zc_target_i386, 4);

	/*
	 * Case 4c: an exit with no enter of its name (none at all, another
	 * name, or the unnamed one when only a named one exists) is an
	 * internal error.
	 */
	CHECK(child_aborts(ABORT_EXIT_WITHOUT_ENTER, "critical exit without an enter for this name"));
	CHECK(child_aborts(ABORT_EXIT_OTHER_NAME, "critical exit without an enter for this name"));
	CHECK(child_aborts(ABORT_EXIT_UNNAMED_ONLY_NAMED, "critical exit without an enter for this name"));

	/*
	 * Case 5: after a return the builder has no block; each builder makes
	 * a new one and emits into it.
	 */
	for (index = 0;
	     index < 8;
	     index++) {
		fixture_open(&f, &zc_target_x86_64, IR_VOID);
		if (index == 6)
			om_critical_enter(&f.builder, NULL);

		fixture_ret(&f, ir_opd_none());
		CHECK(f.builder.block == NULL);
		switch (index) {
		case 0:
			om_thread_num(&f.builder);
			break;
		case 1:
			om_barrier(&f.builder);
			break;
		case 2:
			om_flush(&f.builder);
			break;
		case 3:
			om_single_begin(&f.builder);
			break;
		case 4:
			om_ws_end(&f.builder, 0);
			break;
		case 5:
			om_critical_enter(&f.builder, "x");
			break;
		case 6:
			om_critical_exit(&f.builder, NULL);
			break;
		default:
			om_rt_call(&f.builder, OM_RT_TEAM_SIZE, NULL, 0);
			break;
		}

		/* A new block, the second of the function, holds the emitted instructions. */
		CHECK(f.builder.block != NULL);
		if (f.builder.block != NULL) {
			CHECK_U64(f.builder.block->index, 1);
			CHECK(ir_inst_count(f.builder.block) >= 1);
		}

		CHECK_U64(ir_block_count(f.func), 2);
		fixture_ret(&f, ir_opd_none());
		expect_verified(&f);
		fixture_close(&f);
	}

	/*
	 * Case 6.  Expected from the builder's description: one internal kept
	 * object of the size of a pointer whose image holds the address of
	 * the runtime's __zomp_abi_v1 (an undefined object), made once.
	 */
	fixture_open(&f, &zc_target_x86_64, IR_VOID);
	number = ir_symbol_count(&f.module);
	om_rt_abi_mark(&f.module);
	om_rt_abi_mark(&f.module);
	CHECK_U64(ir_symbol_count(&f.module), number + 2);
	symbol = find_symbol(&f, "__zomp_abi_v1.ref");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->kind, IR_SYM_OBJECT);
		CHECK_I64(symbol->linkage, IR_LINK_INTERNAL);
		CHECK_I64(symbol->keep, 1);
		CHECK_I64(symbol->read_only, 0);
		CHECK_I64(symbol->defined, 1);
		CHECK_U64(symbol->size, 8);
		CHECK_U64(symbol->align, 8);
		CHECK(symbol->data != NULL);
		if (symbol->data != NULL) {
			CHECK_U64(symbol->data->bytes.length, 8);
			CHECK_U64(symbol->data->relocs.count, 1);
			if (symbol->data->relocs.count == 1) {
				reloc = zc_vec_at(&symbol->data->relocs, 0);
				CHECK_U64(reloc->offset, 0);
				CHECK_I64(reloc->addend, 0);
				CHECK_U64(reloc->symbol, ir_symbol_find(&f.module, "__zomp_abi_v1"));
			}
		}
	}

	symbol = find_symbol(&f, "__zomp_abi_v1");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->kind, IR_SYM_OBJECT);
		CHECK_I64(symbol->linkage, IR_LINK_EXTERNAL);
		CHECK_I64(symbol->defined, 0);
	}

	/* The ABI mark alone is not a use of the runtime's calls. */
	CHECK_I64(f.module.omp_runtime_used, 0);
	fixture_ret(&f, ir_opd_none());
	expect_verified(&f);
	fixture_close(&f);

	/* On a target with 4-byte pointers the object is 4 bytes. */
	fixture_open(&f, &zc_target_i386, IR_VOID);
	om_rt_abi_mark(&f.module);
	symbol = find_symbol(&f, "__zomp_abi_v1.ref");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->size, 4);
		CHECK_U64(symbol->align, 4);
	}

	fixture_ret(&f, ir_opd_none());
	expect_verified(&f);
	fixture_close(&f);

	/*
	 * Case 6b.  Expected by hand: outside any fork the thread number is 0
	 * and the single block is run (1), so main returns 0 + 1 * 10 = 10; a
	 * module with the ABI mark starts as one without it.
	 */
	fixture_open_module(&f, &zc_target_x86_64);
	make_single_program(&f.module, 1);
	run_main(&f.module, 10, 0);
	fixture_close(&f);

	/*
	 * Case 7: the constants against the runtime's zomp.h.
	 */
	CHECK_U64(OM_SCHED_STATIC, ZOMP_SCHED_STATIC);
	CHECK_U64(OM_SCHED_DYNAMIC, ZOMP_SCHED_DYNAMIC);
	CHECK_U64(OM_SCHED_GUIDED, ZOMP_SCHED_GUIDED);
	CHECK_U64(OM_SCHED_AUTO, ZOMP_SCHED_AUTO);
	CHECK_U64(OM_SCHED_RUNTIME, ZOMP_SCHED_RUNTIME);
	CHECK_U64(OM_SCHED_KIND_MASK, ZOMP_SCHED_KIND_MASK);
	CHECK_U64(OM_SCHED_MONOTONIC, ZOMP_SCHED_MONOTONIC);
	CHECK_U64(OM_SCHED_NONMONOTONIC, ZOMP_SCHED_NONMONOTONIC);
	CHECK_U64(OM_SCHED_ORDERED, ZOMP_SCHED_ORDERED);
	CHECK_U64(OM_WS_NOWAIT, ZOMP_WS_NOWAIT);
	CHECK_U64(OM_FORK_SERIAL, ZOMP_FORK_SERIAL);
	CHECK_U64(IR_OMP_F_PROC_BIND_SHIFT, ZOMP_FORK_PROC_BIND_SHIFT);
	CHECK_U64(IR_OMP_F_PROC_BIND_MASK, ZOMP_FORK_PROC_BIND_MASK);
	CHECK_U64((IR_OMP_F_UNTIED | IR_OMP_F_MERGEABLE | IR_OMP_F_PROC_BIND_MASK) & 0xffU, 0);

	/*
	 * Case 8.  Expected by hand: outside a fork the thread number is 0
	 * and the single block is run (the result is 1), so main exits with
	 * 0 + 1 * 10 = 10; the barrier, flush, end of worksharing and the
	 * critical sections do nothing.
	 */
	fixture_open_module(&f, &zc_target_x86_64);
	make_single_program(&f.module, 0);
	run_main(&f.module, 10, 0);
	fixture_close(&f);

	/*
	 * Case 9.  Expected from [OMP52] 10.1.1 (printed page 226) and 11.1:
	 * a team of 4 runs the body in threads 0, 1, 2 and 3, so the numbers
	 * add to 0 + 1 + 2 + 3 = 6; one thread runs the single block, so
	 * that sum is 1.  main returns 6 * 16 + 1 = 97.
	 */
	fixture_open_module(&f, &zc_target_x86_64);

	/* The body adds the thread number and the single result to two sums in the context. */
	body_symbol = ir_symbol_get(&f.module, "body", IR_SYM_FUNCTION);
	body = ir_func_new(&f.module, body_symbol, IR_VOID, NULL, 0);
	ir_builder_init(&b2, &f.module, body);
	ir_builder_set_block(&b2, ir_block_new(body));
	ir_param_add(body, IR_I64, NULL);
	ir_param_add(body, IR_I32, NULL);
	address = ir_param_at(body, 0)->vreg;
	v = om_thread_num(&b2);
	total_thread = ir_emit_load(&b2, IR_I32, ir_opd_vreg(address), 0, 4, 0);
	total_thread = ir_emit_binary(&b2, IR_ADD, IR_I32, ir_opd_vreg(total_thread), ir_opd_vreg(v));
	ir_emit_store(&b2, IR_I32, ir_opd_vreg(address), 0, ir_opd_vreg(total_thread), 4, 0);
	v = om_single_begin(&b2);
	total_single = ir_emit_load(&b2, IR_I32, ir_opd_vreg(address), 4, 4, 0);
	total_single = ir_emit_binary(&b2, IR_ADD, IR_I32, ir_opd_vreg(total_single), ir_opd_vreg(v));
	ir_emit_store(&b2, IR_I32, ir_opd_vreg(address), 4, ir_opd_vreg(total_single), 4, 0);
	om_barrier(&b2);
	ir_emit_ret(&b2, ir_opd_none());

	/* main zeroes the sums, forks the body and returns sum of threads * 16 + sum of singles. */
	number = ir_symbol_get(&f.module, "main", IR_SYM_FUNCTION);
	f.func = ir_func_new(&f.module, number, IR_I32, NULL, 0);
	ir_builder_init(&f.builder, &f.module, f.func);
	ir_builder_set_block(&f.builder, ir_block_new(f.func));
	slot = ir_slot_new(f.func, 8, 4, "sums");
	address = ir_emit_slotaddr(&f.builder, slot);
	ir_emit_store(&f.builder, IR_I32, ir_opd_vreg(address), 0, ir_opd_imm(0), 4, 0);
	ir_emit_store(&f.builder, IR_I32, ir_opd_vreg(address), 4, ir_opd_imm(0), 4, 0);
	args[0] = ir_opd_vreg(ir_emit_globaladdr(&f.builder, body_symbol, 0));
	args[1] = ir_opd_vreg(address);
	args[2] = ir_opd_imm(0);
	args[3] = ir_opd_imm(0);
	om_rt_call(&f.builder, OM_RT_FORK, args, 4);
	total_thread = ir_emit_load(&f.builder, IR_I32, ir_opd_vreg(address), 0, 4, 0);
	total_single = ir_emit_load(&f.builder, IR_I32, ir_opd_vreg(address), 4, 4, 0);
	scaled = ir_emit_binary(&f.builder, IR_MUL, IR_I32, ir_opd_vreg(total_thread), ir_opd_imm(16));
	v = ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(scaled), ir_opd_vreg(total_single));
	ir_emit_ret(&f.builder, ir_opd_vreg(v));
	run_main(&f.module, 97, 4);
	fixture_close(&f);

	/* Prints the summary line the test runner reads. */
	status = check_report("test_om_sync");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
