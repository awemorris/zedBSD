/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The IR interpreter, the reference the tests compare the front end and the
 * code generators against.
 *
 * Memory is a sorted list of regions (globals, functions, heap blocks, stack
 * frames); every access is checked against a live region, so out-of-bounds
 * and use-after-free accesses trap instead of corrupting the host.  Floating
 * values are computed with the software arithmetic of lib/zc_float.c, so
 * the results do not depend on the host.  External calls are limited to a
 * small built-in set (putchar, exit, abort, malloc, free, memcpy, memset,
 * strlen and a subset of printf) and to the runtime helpers a lowered module
 * calls (64-bit division, remainder, multiplication and shifts, and software
 * floating-point arithmetic, conversion and comparison), which are computed
 * with the software arithmetic of lib/zc_num.c.
 *
 * A call of the OpenMP runtime's __zomp_fork runs the region body once for
 * each thread of the team, one thread after another in one interpreter
 * thread: every frame knows its thread number and team size, which the
 * functions it calls inherit.  The rest of the runtime's entries (the
 * worksharing, barrier, reduction, atomic, critical and ordered entries) and
 * the omp_* routines are run by the interpreter too: a worksharing loop or a
 * single construct goes to thread 0, a barrier or a critical section does
 * nothing, a lock that would have to wait stops the run, and the clock
 * counts one nanosecond a step.  The module's reference to the runtime's ABI
 * mark is a read-only byte the interpreter provides.
 *
 * The interpreted address space is as wide as the module's pointers (64 or 32
 * bits) and never holds a host pointer.  From low to high: functions at
 * 0x10000, globals at 0x1000000, the stack at 0x40000000, the argv block at
 * 0x80000000, then the heap and the variable-argument areas: at 2^32 and 2^36
 * for 64-bit pointers, at 0x90000000 and 0xE0000000 (up to 0xFFFFFFF0) for
 * 32-bit ones.  Every region is aligned to 16 bytes and separated from the
 * next by at least 16 bytes, so that an access one past the end of an object
 * lands in a gap and traps.  A stack frame's regions are dropped when the call
 * returns, and the next call reuses their addresses; the heap never reuses an
 * address, so a use after free is always caught.
 *
 * Integers in memory use the target's byte order (the target's big_endian);
 * a pointer is as many bytes as the target's pointer and its register has
 * the pointer's IR type.  The private cells the interpreter keeps for "..."
 * arguments and va_list cursors do not depend on the target's byte order.
 *
 * Design idea from: the basic-block execution of a typed three-address code
 * as in [LLVMLR] "Functions"; integer operations wrap modulo 2^width as in
 * [WASM] 4.3.2 Integer Operations.
 *
 * Procedure referenced: ISO C90 7.9.6.1 (the meaning of the flag, width,
 * precision and conversion fields of the printf subset).
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* The address where the functions' regions start. */
#define ADDRESS_FUNCTIONS ((uint64_t)0x10000)

/* The address where the global objects' regions start. */
#define ADDRESS_GLOBALS ((uint64_t)0x1000000)

/* The address where the stack grows up from. */
#define ADDRESS_STACK ((uint64_t)0x40000000)

/* The address of the argv block, which is also the end of the stack. */
#define ADDRESS_ARGV ((uint64_t)0x80000000)

/* The address where the heap regions start, for 64-bit pointers. */
#define ADDRESS_HEAP_64 ((uint64_t)1 << 32)

/* The address where the variable-argument regions start, for 64-bit pointers. */
#define ADDRESS_AUX_64 ((uint64_t)1 << 36)

/* The addresses where the heap and the variable-argument regions start, for 32-bit pointers. */
#define ADDRESS_HEAP_32 ((uint64_t)0x90000000)
#define ADDRESS_AUX_32 ((uint64_t)0xE0000000)

/* The end of the 32-bit address space the interpreter hands out; a region must end below it. */
#define ADDRESS_LIMIT_32 ((uint64_t)0xFFFFFFF0)

/* The smallest gap left between two regions. */
#define REGION_GAP ((uint64_t)16)

/* The size of the region that stands for one function. */
#define FUNCTION_REGION_SIZE ((uint64_t)16)

/* The size of the region of one variable-argument cursor: base, offset, total. */
#define CURSOR_SIZE ((uint64_t)24)

/* The step limit used when the options say 0. */
#define DEFAULT_STEP_LIMIT ((uint64_t)100000000)

/* The call depth limit used when the options say 0. */
#define DEFAULT_DEPTH_LIMIT 10000U

/* The heap and stack limit in bytes used when the options say 0. */
#define DEFAULT_MEMORY_LIMIT ((uint64_t)256 * 1024 * 1024)

/* The longest field width or precision the printf subset accepts. */
#define PRINTF_FIELD_MAX 4096

/* The serial bit of __zomp_fork's flags (ABI version 1): the region runs as a team of 1. */
#define INTERP_FORK_SERIAL 0x1U

/* The name of the runtime's fork entry, which the interpreter runs itself. */
#define INTERP_FORK_NAME "__zomp_fork"

/* The number of arguments of __zomp_fork: body, context, requested threads, flags. */
#define INTERP_FORK_ARGS 4U

/* The active levels an OpenMP run may nest at the start (max-active-levels-var). */
#define INTERP_OMP_MAX_ACTIVE_LEVELS 1

/*
 * The name of the object the OpenMP runtime of ABI version 1 defines;
 * outlined modules refer to it.
 */
#define INTERP_ABI_MARK "__zomp_abi_v1"

/* The most active levels the interpreter supports. */
#define INTERP_OMP_SUPPORTED_LEVELS 1

/* The state of a lock, kept in its first four bytes. */
#define LOCK_UNINITIALIZED 0U
#define LOCK_FREE 1U
#define LOCK_SET 2U

/* One nanosecond in seconds is 1 / 10^9; a step counts as one nanosecond. */
#define INTERP_NANOSECONDS 1000000000U

/*
 * What a region of interpreted memory stands for.
 */
enum interp_region_kind {
	REGION_GLOBAL,
	REGION_FUNCTION,
	REGION_STACK,
	REGION_HEAP,
	REGION_VARARG,
	REGION_ARGV
};

/*
 * The outcome of checking one memory access.
 */
enum interp_access {
	ACCESS_OK,
	ACCESS_OUT_OF_BOUNDS,
	ACCESS_FREED,
	ACCESS_READ_ONLY
};

/*
 * What running a built-in function did.
 */
enum interp_builtin_status {
	BUILTIN_DONE,
	BUILTIN_STOPPED,
	BUILTIN_UNKNOWN
};

/*
 * The built-in external functions, by the number the dispatch uses.
 */
enum builtin_id {
	BUILTIN_ID_NONE,
	BUILTIN_ID_PUTCHAR,
	BUILTIN_ID_MALLOC,
	BUILTIN_ID_FREE,
	BUILTIN_ID_MEMCPY,
	BUILTIN_ID_MEMSET,
	BUILTIN_ID_STRLEN,
	BUILTIN_ID_PRINTF,
	BUILTIN_ID_EXIT,
	BUILTIN_ID_ABORT
};

/*
 * One built-in's name and number.
 */
struct builtin_entry {
	const char *name;
	enum builtin_id id;
};

/*
 * The built-in external functions the interpreter runs itself; any other
 * function without a body is an undefined function.
 */
static const struct builtin_entry builtin_table[] = {
	{ "putchar", BUILTIN_ID_PUTCHAR },
	{ "malloc", BUILTIN_ID_MALLOC },
	{ "free", BUILTIN_ID_FREE },
	{ "memcpy", BUILTIN_ID_MEMCPY },
	{ "memset", BUILTIN_ID_MEMSET },
	{ "strlen", BUILTIN_ID_STRLEN },
	{ "printf", BUILTIN_ID_PRINTF },
	{ "exit", BUILTIN_ID_EXIT },
	{ "abort", BUILTIN_ID_ABORT }
};

/*
 * The OpenMP built-ins, by the number the dispatch uses.
 */
enum omp_id {
	OMP_ID_THREAD_NUM,
	OMP_ID_TEAM_SIZE,
	OMP_ID_WS_LOOP,
	OMP_ID_WS_NEXT,
	OMP_ID_WS_SINGLE,
	OMP_ID_NOTHING,
	OMP_ID_GET_THREAD_NUM,
	OMP_ID_GET_NUM_THREADS,
	OMP_ID_GET_MAX_THREADS,
	OMP_ID_SET_NUM_THREADS,
	OMP_ID_IN_PARALLEL,
	OMP_ID_GET_LEVEL,
	OMP_ID_GET_ACTIVE_LEVEL,
	OMP_ID_GET_ANCESTOR,
	OMP_ID_GET_TEAM_SIZE,
	OMP_ID_SET_DYNAMIC,
	OMP_ID_GET_DYNAMIC,
	OMP_ID_SET_SCHEDULE,
	OMP_ID_GET_SCHEDULE,
	OMP_ID_SET_MAX_ACTIVE,
	OMP_ID_GET_MAX_ACTIVE,
	OMP_ID_GET_SUPPORTED,
	OMP_ID_GET_THREAD_LIMIT,
	OMP_ID_GET_NUM_PROCS,
	OMP_ID_GET_PROC_BIND,
	OMP_ID_GET_WTIME,
	OMP_ID_GET_WTICK,
	OMP_ID_LOCK_INIT,
	OMP_ID_LOCK_DESTROY,
	OMP_ID_LOCK_SET,
	OMP_ID_LOCK_UNSET,
	OMP_ID_LOCK_TEST,
	OMP_ID_NEST_INIT,
	OMP_ID_NEST_DESTROY,
	OMP_ID_NEST_SET,
	OMP_ID_NEST_UNSET,
	OMP_ID_NEST_TEST
};

/*
 * One OpenMP built-in's name, number and types.  The signature's first
 * character is the result and the others are the arguments: v void, i 32-bit
 * integer, l 64-bit integer, d double, p pointer.
 */
struct omp_entry {
	const char *name;
	enum omp_id id;
	const char *signature;
};

/*
 * The OpenMP functions the interpreter runs itself (the runtime's
 * __zomp_* entries and the omp_* routines); a program that defines a
 * function of the same name runs its own.
 */
static const struct omp_entry omp_table[] = {
	{ "__zomp_thread_num", OMP_ID_THREAD_NUM, "i" },
	{ "__zomp_team_size", OMP_ID_TEAM_SIZE, "i" },
	{ "__zomp_ws_loop", OMP_ID_WS_LOOP, "vlil" },
	{ "__zomp_ws_next", OMP_ID_WS_NEXT, "ipp" },
	{ "__zomp_ws_single", OMP_ID_WS_SINGLE, "i" },
	{ "__zomp_ws_end", OMP_ID_NOTHING, "vi" },
	{ "__zomp_barrier", OMP_ID_NOTHING, "v" },
	{ "__zomp_reduce_enter", OMP_ID_NOTHING, "v" },
	{ "__zomp_reduce_exit", OMP_ID_NOTHING, "v" },
	{ "__zomp_atomic_enter", OMP_ID_NOTHING, "v" },
	{ "__zomp_atomic_exit", OMP_ID_NOTHING, "v" },
	{ "__zomp_critical_enter", OMP_ID_NOTHING, "vpp" },
	{ "__zomp_critical_exit", OMP_ID_NOTHING, "vp" },
	{ "__zomp_ordered_enter", OMP_ID_NOTHING, "vl" },
	{ "__zomp_ordered_exit", OMP_ID_NOTHING, "vl" },
	{ "__zomp_ordered_skip", OMP_ID_NOTHING, "vl" },
	{ "omp_get_thread_num", OMP_ID_GET_THREAD_NUM, "i" },
	{ "omp_get_num_threads", OMP_ID_GET_NUM_THREADS, "i" },
	{ "omp_get_max_threads", OMP_ID_GET_MAX_THREADS, "i" },
	{ "omp_set_num_threads", OMP_ID_SET_NUM_THREADS, "vi" },
	{ "omp_in_parallel", OMP_ID_IN_PARALLEL, "i" },
	{ "omp_get_level", OMP_ID_GET_LEVEL, "i" },
	{ "omp_get_active_level", OMP_ID_GET_ACTIVE_LEVEL, "i" },
	{ "omp_get_ancestor_thread_num", OMP_ID_GET_ANCESTOR, "ii" },
	{ "omp_get_team_size", OMP_ID_GET_TEAM_SIZE, "ii" },
	{ "omp_set_dynamic", OMP_ID_SET_DYNAMIC, "vi" },
	{ "omp_get_dynamic", OMP_ID_GET_DYNAMIC, "i" },
	{ "omp_set_schedule", OMP_ID_SET_SCHEDULE, "vii" },
	{ "omp_get_schedule", OMP_ID_GET_SCHEDULE, "vpp" },
	{ "omp_set_max_active_levels", OMP_ID_SET_MAX_ACTIVE, "vi" },
	{ "omp_get_max_active_levels", OMP_ID_GET_MAX_ACTIVE, "i" },
	{ "omp_get_supported_active_levels", OMP_ID_GET_SUPPORTED, "i" },
	{ "omp_get_thread_limit", OMP_ID_GET_THREAD_LIMIT, "i" },
	{ "omp_get_num_procs", OMP_ID_GET_NUM_PROCS, "i" },
	{ "omp_get_proc_bind", OMP_ID_GET_PROC_BIND, "i" },
	{ "omp_get_wtime", OMP_ID_GET_WTIME, "d" },
	{ "omp_get_wtick", OMP_ID_GET_WTICK, "d" },
	{ "omp_init_lock", OMP_ID_LOCK_INIT, "vp" },
	{ "omp_init_lock_with_hint", OMP_ID_LOCK_INIT, "vpi" },
	{ "omp_destroy_lock", OMP_ID_LOCK_DESTROY, "vp" },
	{ "omp_set_lock", OMP_ID_LOCK_SET, "vp" },
	{ "omp_unset_lock", OMP_ID_LOCK_UNSET, "vp" },
	{ "omp_test_lock", OMP_ID_LOCK_TEST, "ip" },
	{ "omp_init_nest_lock", OMP_ID_NEST_INIT, "vp" },
	{ "omp_init_nest_lock_with_hint", OMP_ID_NEST_INIT, "vpi" },
	{ "omp_destroy_nest_lock", OMP_ID_NEST_DESTROY, "vp" },
	{ "omp_set_nest_lock", OMP_ID_NEST_SET, "vp" },
	{ "omp_unset_nest_lock", OMP_ID_NEST_UNSET, "vp" },
	{ "omp_test_nest_lock", OMP_ID_NEST_TEST, "ip" }
};

/*
 * The operations of the runtime helper functions (the libgcc and compiler-rt
 * names a lowered module calls).
 */
enum helper_op {
	HELPER_SDIV,
	HELPER_UDIV,
	HELPER_SREM,
	HELPER_UREM,
	HELPER_MUL,
	HELPER_SHL,
	HELPER_LSHR,
	HELPER_ASHR,
	HELPER_FADD,
	HELPER_FSUB,
	HELPER_FMUL,
	HELPER_FDIV,
	HELPER_FPEXT,
	HELPER_FPTRUNC,
	HELPER_SITOFP,
	HELPER_UITOFP,
	HELPER_FPTOSI,
	HELPER_FPTOUI,
	HELPER_FEQ,
	HELPER_FNE,
	HELPER_FGE,
	HELPER_FGT,
	HELPER_FLE,
	HELPER_FLT
};

/*
 * One runtime helper: its name, operation, and the IR types of its result and
 * of its one or two arguments (right is IR_VOID for a one-argument helper).
 */
struct helper_entry {
	const char *name;
	enum helper_op op;
	enum ir_type result;
	enum ir_type left;
	enum ir_type right;
};

/*
 * The runtime helpers the interpreter runs itself, computed with the
 * software arithmetic of lib/zc_num.c.  The names and argument types follow
 * the compiler runtime library; a call whose types differ from the entry is
 * a trap.
 */
static const struct helper_entry helper_table[] = {
	{ "__divdi3", HELPER_SDIV, IR_I64, IR_I64, IR_I64 },
	{ "__udivdi3", HELPER_UDIV, IR_I64, IR_I64, IR_I64 },
	{ "__moddi3", HELPER_SREM, IR_I64, IR_I64, IR_I64 },
	{ "__umoddi3", HELPER_UREM, IR_I64, IR_I64, IR_I64 },
	{ "__muldi3", HELPER_MUL, IR_I64, IR_I64, IR_I64 },
	{ "__ashldi3", HELPER_SHL, IR_I64, IR_I64, IR_I32 },
	{ "__lshrdi3", HELPER_LSHR, IR_I64, IR_I64, IR_I32 },
	{ "__ashrdi3", HELPER_ASHR, IR_I64, IR_I64, IR_I32 },
	{ "__addsf3", HELPER_FADD, IR_F32, IR_F32, IR_F32 },
	{ "__subsf3", HELPER_FSUB, IR_F32, IR_F32, IR_F32 },
	{ "__mulsf3", HELPER_FMUL, IR_F32, IR_F32, IR_F32 },
	{ "__divsf3", HELPER_FDIV, IR_F32, IR_F32, IR_F32 },
	{ "__adddf3", HELPER_FADD, IR_F64, IR_F64, IR_F64 },
	{ "__subdf3", HELPER_FSUB, IR_F64, IR_F64, IR_F64 },
	{ "__muldf3", HELPER_FMUL, IR_F64, IR_F64, IR_F64 },
	{ "__divdf3", HELPER_FDIV, IR_F64, IR_F64, IR_F64 },
	{ "__extendsfdf2", HELPER_FPEXT, IR_F64, IR_F32, IR_VOID },
	{ "__truncdfsf2", HELPER_FPTRUNC, IR_F32, IR_F64, IR_VOID },
	{ "__floatsisf", HELPER_SITOFP, IR_F32, IR_I32, IR_VOID },
	{ "__floatsidf", HELPER_SITOFP, IR_F64, IR_I32, IR_VOID },
	{ "__floatdisf", HELPER_SITOFP, IR_F32, IR_I64, IR_VOID },
	{ "__floatdidf", HELPER_SITOFP, IR_F64, IR_I64, IR_VOID },
	{ "__floatunsisf", HELPER_UITOFP, IR_F32, IR_I32, IR_VOID },
	{ "__floatunsidf", HELPER_UITOFP, IR_F64, IR_I32, IR_VOID },
	{ "__floatundisf", HELPER_UITOFP, IR_F32, IR_I64, IR_VOID },
	{ "__floatundidf", HELPER_UITOFP, IR_F64, IR_I64, IR_VOID },
	{ "__fixsfsi", HELPER_FPTOSI, IR_I32, IR_F32, IR_VOID },
	{ "__fixdfsi", HELPER_FPTOSI, IR_I32, IR_F64, IR_VOID },
	{ "__fixsfdi", HELPER_FPTOSI, IR_I64, IR_F32, IR_VOID },
	{ "__fixdfdi", HELPER_FPTOSI, IR_I64, IR_F64, IR_VOID },
	{ "__fixunssfsi", HELPER_FPTOUI, IR_I32, IR_F32, IR_VOID },
	{ "__fixunsdfsi", HELPER_FPTOUI, IR_I32, IR_F64, IR_VOID },
	{ "__fixunssfdi", HELPER_FPTOUI, IR_I64, IR_F32, IR_VOID },
	{ "__fixunsdfdi", HELPER_FPTOUI, IR_I64, IR_F64, IR_VOID },
	{ "__eqsf2", HELPER_FEQ, IR_I32, IR_F32, IR_F32 },
	{ "__nesf2", HELPER_FNE, IR_I32, IR_F32, IR_F32 },
	{ "__gesf2", HELPER_FGE, IR_I32, IR_F32, IR_F32 },
	{ "__gtsf2", HELPER_FGT, IR_I32, IR_F32, IR_F32 },
	{ "__lesf2", HELPER_FLE, IR_I32, IR_F32, IR_F32 },
	{ "__ltsf2", HELPER_FLT, IR_I32, IR_F32, IR_F32 },
	{ "__eqdf2", HELPER_FEQ, IR_I32, IR_F64, IR_F64 },
	{ "__nedf2", HELPER_FNE, IR_I32, IR_F64, IR_F64 },
	{ "__gedf2", HELPER_FGE, IR_I32, IR_F64, IR_F64 },
	{ "__gtdf2", HELPER_FGT, IR_I32, IR_F64, IR_F64 },
	{ "__ledf2", HELPER_FLE, IR_I32, IR_F64, IR_F64 },
	{ "__ltdf2", HELPER_FLT, IR_I32, IR_F64, IR_F64 }
};

/*
 * The shapes of the sized atomic functions of the C library, which an
 * atomic operation wider than the target's instructions was rewritten into.
 */
enum atomic_form {
	ATOMIC_FORM_LOAD,		/* T f(ptr, int) */
	ATOMIC_FORM_STORE,		/* void f(ptr, T, int) */
	ATOMIC_FORM_RMW,		/* T f(ptr, T, int): the old value */
	ATOMIC_FORM_COMPARE_EXCHANGE	/* i8 f(ptr, ptr, T, int, int) */
};

/*
 * One sized atomic function: its name, shape, the operation of a
 * read-modify-write, the type T of the object and the type of the result.
 */
struct atomic_helper_entry {
	const char *name;
	enum atomic_form form;
	enum ir_rmw_op rmw;
	enum ir_type value;
	enum ir_type result;
};

/*
 * The nine functions of one size: load, store, exchange, compare_exchange and
 * the five fetch operations.  An operation is a trap on a call whose types
 * differ from the shape.
 */
#define ATOMIC_ENTRIES(size, type) \
	{ "__atomic_load_" #size, ATOMIC_FORM_LOAD, IR_RMW_XCHG, type, type }, \
	{ "__atomic_store_" #size, ATOMIC_FORM_STORE, IR_RMW_XCHG, type, IR_VOID }, \
	{ "__atomic_exchange_" #size, ATOMIC_FORM_RMW, IR_RMW_XCHG, type, type }, \
	{ "__atomic_compare_exchange_" #size, ATOMIC_FORM_COMPARE_EXCHANGE, IR_RMW_XCHG, type, IR_I8 }, \
	{ "__atomic_fetch_add_" #size, ATOMIC_FORM_RMW, IR_RMW_ADD, type, type }, \
	{ "__atomic_fetch_sub_" #size, ATOMIC_FORM_RMW, IR_RMW_SUB, type, type }, \
	{ "__atomic_fetch_and_" #size, ATOMIC_FORM_RMW, IR_RMW_AND, type, type }, \
	{ "__atomic_fetch_or_" #size, ATOMIC_FORM_RMW, IR_RMW_OR, type, type }, \
	{ "__atomic_fetch_xor_" #size, ATOMIC_FORM_RMW, IR_RMW_XOR, type, type }

/*
 * The sized atomic functions the interpreter runs itself, in a run of one
 * thread: the order arguments are not looked at.
 */
static const struct atomic_helper_entry atomic_helper_table[] = {
	ATOMIC_ENTRIES(1, IR_I8),
	ATOMIC_ENTRIES(2, IR_I16),
	ATOMIC_ENTRIES(4, IR_I32),
	ATOMIC_ENTRIES(8, IR_I64)
};

/*
 * One region of interpreted memory: its base address, size, bytes, kind
 * (global, function, heap, stack), whether it is still live, and its owner.
 *
 * The owner is the symbol number of a global or function, and the call depth
 * of a stack or variable-argument region.  A region of the stack or of the
 * variable-argument area lives until the call that made it returns; a heap
 * region stays in the list after free, with live 0, so that a later access
 * is reported as a use after free.
 */
struct interp_region {
	uint64_t base;
	uint64_t size;
	unsigned char *bytes;		/* NULL for a function and for a freed block */
	unsigned kind;
	int live;
	uint32_t owner;
	int read_only;
};

/*
 * One active call: the function, its registers (integer and floating), its
 * variadic argument region, and where the caller resumes.
 *
 * Integer registers hold the value zero-extended from the register's type;
 * floating registers hold a value already rounded to the register's format.
 * The frames of the active calls form a chain on the heap, innermost first
 * through caller; a frame is made when the call starts and dropped when it
 * returns, so the interpreter's own recursion does not follow the program's.
 */
struct interp_frame {
	const struct ir_func *func;
	uint64_t *vregs;
	struct zc_fp *fvals;
	uint64_t *slot_bases;		/* address of each slot */
	uint64_t stack_mark;		/* the stack top when the call began */
	uint64_t aux_mark;		/* the variable-argument top when the call began */
	uint64_t vararg_base;		/* the region of the "..." arguments, or 0 */
	uint64_t vararg_size;
	uint32_t block_index;		/* the block being run */
	uint32_t inst_index;		/* the instruction being run, or the next one to run after a call */
	struct interp_frame *caller;	/* the frame that made the call, or NULL for the entry */
	const struct ir_call *call;	/* the calling instruction's description, or NULL for the entry */
	const struct ir_inst *call_inst;	/* the calling instruction, whose register takes the result */
	uint64_t *result_out;		/* the entry's integer result goes here */
	struct zc_fp *fresult_out;	/* the entry's floating result goes here */
	uint64_t return_value;		/* set by IR_RET: the integer or the address of a BLK */
	struct zc_fp return_fvalue;	/* set by IR_RET: the floating value */
	int32_t omp_thread;		/* inherited by the calls: the number of the thread in its team */
	int32_t omp_team_size;		/* inherited: the size of that team */
	int32_t omp_level;		/* inherited: the parallel regions around the call */
	int32_t omp_active_level;	/* inherited: the active ones among them (0 or 1 here) */
	int32_t omp_active_at;		/* inherited: the level of the active region, or 0 */
	int32_t omp_active_thread;	/* inherited: the thread's number in the active region */
	int32_t omp_active_size;	/* inherited: the size of the active region's team */
	uint32_t omp_fork_next;		/* not inherited, a fork's frame only: the next thread to run, 0 between forks */
	uint32_t omp_fork_team;		/* not inherited: the team size of the fork being run, fixed at its first run */
	int omp_repeat;			/* not inherited: run the calling instruction again when the callee returns */
};

/*
 * The state of one run: the module, the options, the result being filled,
 * the regions sorted by base, the next free addresses, and the step and
 * depth counts.
 *
 * It is created by ir_interp_run on its host stack and lives until the run
 * ends; stopped becomes 1 as soon as the run ends for any reason, and every
 * function then returns 1 up to the caller of the entry.
 */
struct interp {
	const struct ir_module *module;
	struct ir_interp_result *result;
	uint64_t step_limit;
	unsigned depth_limit;
	uint64_t memory_limit;
	struct zc_vec regions;		/* struct interp_region *, sorted by base */
	uint64_t *symbol_base;		/* the address of each symbol */
	uint64_t function_next;
	uint64_t global_next;
	uint64_t stack_top;
	uint64_t heap_next;
	uint64_t aux_next;
	uint64_t heap_live;		/* bytes of live heap blocks */
	uint64_t aux_start;		/* where the variable-argument area begins, which is also where the heap must stop */
	uint64_t address_limit;		/* no region may end past this address */
	enum ir_type pointer_type;	/* the IR type of an address: I32 or I64 */
	unsigned pointer_size;		/* the bytes of a pointer in memory: 4 or 8 */
	unsigned long_width;		/* the bits of the target's long, which the printf length "l" reads */
	int big_endian;			/* 1 when integers in memory are most significant byte first */
	unsigned depth;			/* nested calls now */
	int stopped;
	struct interp_frame *frame;	/* the innermost frame, which runs next; NULL when the entry has returned */
	const struct ir_inst *current_inst;
	/*
	 * The OpenMP settings of the run.  They are kept once for the whole run,
	 * not once per task, so a region that sets one changes it for every
	 * thread (a simplification: such a program is not run as a sequential
	 * team).
	 */
	int32_t omp_limit;		/* thread-limit-var: the largest team */
	int32_t omp_nthreads;		/* nthreads-var, its first element */
	int32_t omp_max_active_levels;	/* max-active-levels-var */
	int32_t omp_dyn;		/* dyn-var, 0 or 1 */
	int32_t omp_sched_kind;		/* run-sched-var: the kind, with the monotonic bit when set */
	int32_t omp_sched_chunk;	/* run-sched-var: the chunk size, 0 for the default */
	/*
	 * The worksharing loop being run.  Threads run one after another and a
	 * loop's begin, next and end calls stay in one thread, so one count and
	 * one flag serve the whole run.
	 */
	int64_t omp_ws_count;		/* the iterations of the loop */
	int omp_ws_given;		/* 1 once thread 0 has taken them */
};

static size_t region_lower_bound(const struct interp *interp, uint64_t address);
static void region_release(struct interp_region *region);
static void regions_remove_from(struct interp *interp, uint64_t low, uint64_t high);
static void interp_release(struct interp *interp);
static void report_start_error(const struct ir_module *module, const char *reason, const char *name);
static int stack_alloc(struct interp *interp, uint64_t size, unsigned align, uint64_t *base);
static int frame_share_slots(struct interp *interp, struct interp_frame *frame);
static int aux_alloc(struct interp *interp, uint64_t size, struct interp_region **region);
static int stop_run(struct interp *interp, enum ir_interp_status status, const char *prefix, const char *reason);
static int run_limit(struct interp *interp, const char *reason);
static int trap_named(struct interp *interp, const struct ir_inst *inst, const char *reason, const char *name);
static int trap_access(struct interp *interp, const struct ir_inst *inst, int code, int is_write);
static unsigned type_width(enum ir_type type);
static enum zc_fp_format type_format(enum ir_type type);
static uint64_t get_int(struct interp *interp, const struct interp_frame *frame, const struct ir_operand *operand, enum ir_type type);
static void frame_set_int(struct interp_frame *frame, ir_vreg vreg, enum ir_type type, uint64_t value);
static void frame_set_float(struct interp_frame *frame, ir_vreg vreg, const struct zc_fp *value);
static int exec_value(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_int_unary(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_memory_block(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_terminator(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst, uint32_t *next_block, int *returned);
static int copy_bytes(struct interp *interp, const struct ir_inst *inst, uint64_t destination, uint64_t source, uint64_t size);
static int read_cstring(struct interp *interp, uint64_t address, uint64_t limit, const unsigned char **text, uint64_t *length);
static int output_append(struct interp *interp, const void *data, size_t size);
static int builtin_putchar(struct interp *interp, const uint64_t *args, unsigned count, uint64_t *result);
static int builtin_malloc(struct interp *interp, const uint64_t *args, unsigned count, uint64_t *result);
static int builtin_free(struct interp *interp, const uint64_t *args, unsigned count);
static int builtin_memcpy(struct interp *interp, const uint64_t *args, unsigned count, uint64_t *result);
static int builtin_memset(struct interp *interp, const uint64_t *args, unsigned count, uint64_t *result);
static int builtin_strlen(struct interp *interp, const uint64_t *args, unsigned count, uint64_t *result);
static uint64_t builtin_arg(const uint64_t *args, unsigned count, unsigned index);
static int printf_field(struct interp *interp, int left, int zero, uint64_t width, const char *prefix, size_t prefix_length, const unsigned char *body, size_t body_length, uint64_t *written);
static int printf_fill(struct interp *interp, unsigned char fill, uint64_t count, uint64_t *written);
static size_t printf_digits(uint64_t value, unsigned base, int upper, char *digits);
static int build_argv(struct interp *interp, int argc, const char *const *argv, uint64_t *address);
static void frame_leave(struct interp *interp, struct interp_frame *frame);
static int interp_return(struct interp *interp, struct interp_frame *frame);
static int interp_run(struct interp *interp);
static int interp_setup_vararg(struct interp *interp, struct interp_frame *frame, const struct ir_call *call, const uint64_t *args, const struct zc_fp *fargs, unsigned params);
static int interp_bind_params(struct interp *interp, struct interp_frame *frame, const uint64_t *args, const struct zc_fp *fargs, unsigned supplied);

static int interp_layout(struct interp *interp);
static struct interp_region *region_new(struct interp *interp, unsigned kind, uint64_t base, uint64_t size);
static struct interp_region *region_find(struct interp *interp, uint64_t address);
static int region_access(struct interp *interp, uint64_t address, uint64_t size, int is_write, unsigned char **bytes);
static int interp_call(struct interp *interp, const struct ir_func *func, const uint64_t *args, const struct zc_fp *fargs, const struct ir_call *call, struct interp_frame *caller, uint64_t *result, struct zc_fp *fresult);
static int interp_block(struct interp *interp, struct interp_frame *frame, uint32_t *next_block, int *returned);
static int interp_inst(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst, uint32_t *next_block, int *returned);
static int exec_int_binary(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_float_binary(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_compare(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_convert(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_load(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_store(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_call(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_va(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_stack(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int exec_atomic(struct interp *interp, struct interp_frame *frame, const struct ir_inst *inst);
static int atomic_rmw_value(enum ir_rmw_op op, uint64_t old, uint64_t operand, uint64_t *result);
static enum builtin_id builtin_find(const char *name);
static int exec_builtin(struct interp *interp, const char *name, const uint64_t *args, unsigned count, uint64_t *result);
static int exec_omp_fork(struct interp *interp, struct interp_frame *frame, const uint64_t *args, unsigned count);
static int trap_builtin_types(struct interp *interp, const char *name);
static const struct omp_entry *omp_find(const char *name);
static enum ir_type omp_signature_type(const struct interp *interp, char letter);
static uint64_t omp_int_result(int32_t number);
static int32_t omp_int_argument(uint64_t bits);
static int omp_signature_ok(const struct interp *interp, const struct omp_entry *entry, const struct ir_call *call);
static int exec_omp_builtin(struct interp *interp, const struct omp_entry *entry, const uint64_t *args, uint64_t *value, struct zc_fp *fvalue);
static int omp_builtin_ws_next(struct interp *interp, const uint64_t *args, uint64_t *value);
static int omp_builtin_get_schedule(struct interp *interp, const uint64_t *args);
static int omp_lock_op(struct interp *interp, enum omp_id id, uint64_t address, uint64_t *value);
static int omp_nest_op(struct interp *interp, enum omp_id id, uint64_t address, uint64_t *value);
static int omp_lock_bytes(struct interp *interp, uint64_t address, unsigned size, unsigned char **bytes);
static int module_has_omp_region(const struct ir_module *module);
static int builtin_printf(struct interp *interp, const uint64_t *args, unsigned count, uint64_t *result);
static const struct helper_entry *helper_find(const char *name);
static int helper_signature_ok(const struct helper_entry *helper, const struct ir_call *call);
static const struct atomic_helper_entry *atomic_helper_find(const char *name);
static int atomic_helper_signature_ok(const struct interp *interp, const struct atomic_helper_entry *helper, const struct ir_call *call);
static int exec_atomic_helper(struct interp *interp, const struct ir_inst *inst, const struct atomic_helper_entry *helper, const uint64_t *args, uint64_t *value);
static int exec_helper(struct interp *interp, const struct ir_inst *inst, const struct helper_entry *helper, const uint64_t *args, const struct zc_fp *fargs, uint64_t *value, struct zc_fp *fvalue);
static int helper_integer(struct interp *interp, const struct ir_inst *inst, const struct helper_entry *helper, const uint64_t *args, uint64_t *value);
static int helper_to_int(struct interp *interp, const struct ir_inst *inst, const struct helper_entry *helper, const struct zc_fp *fargs, uint64_t *value);
static void helper_float(const struct helper_entry *helper, const uint64_t *args, const struct zc_fp *fargs, struct zc_fp *fvalue);
static uint64_t helper_compare(const struct helper_entry *helper, const struct zc_fp *fargs);
static uint64_t operand_value(const struct interp_frame *frame, const struct ir_module *module, const struct interp *interp, const struct ir_operand *operand, enum ir_type type);
static void operand_fvalue(const struct interp_frame *frame, const struct ir_operand *operand, struct zc_fp *value);
static int trap(struct interp *interp, const struct ir_inst *inst, const char *reason);

/*
 * Sets the default options: entry "main", no arguments, default limits.
 */
void
ir_interp_options_init(
	struct ir_interp_options *options)
{
	/* The documented defaults; a limit of 0 would also mean these. */
	memset(options, 0, sizeof(*options));
	options->entry = "main";
	options->step_limit = DEFAULT_STEP_LIMIT;
	options->depth_limit = DEFAULT_DEPTH_LIMIT;
	options->memory_limit = DEFAULT_MEMORY_LIMIT;
}

/*
 * Runs the module's entry in the interpreter and fills result.
 *
 * External calls are limited to the built-in set.  Returns 0 when the
 * program ran, whatever its status, or -1 when it cannot start (no entry, an
 * undefined object) after a diagnostic.
 */
int
ir_interp_run(
	const struct ir_module *module,
	const struct ir_interp_options *options,
	struct ir_interp_result *result)
{
	struct interp interp;
	struct interp_frame *frame;
	struct ir_interp_options defaults;
	const char *entry_name;
	uint32_t entry_number;
	const struct ir_symbol *entry_symbol;
	const struct ir_func *entry;
	const struct ir_param *param;
	uint64_t *args;
	struct zc_fp *fargs;
	uint64_t value;
	struct zc_fp fvalue;
	uint64_t argv_address;
	unsigned param_count;
	unsigned index;
	int argc;
	const char *const *argv;
	int status;
	int layout;
	int argv_status;
	int returns_integer;

	/* Starts the result empty, so that a failed start still leaves it freeable. */
	memset(result, 0, sizeof(*result));
	zc_buf_init(&result->output);
	result->status = IR_INTERP_EXIT;

	/* Takes the default options when the caller gave none. */
	if (options == NULL) {
		ir_interp_options_init(&defaults);
		options = &defaults;
	}

	/* A function that still has an OpenMP region means the outlining pass was forgotten. */
	if (module_has_omp_region(module))
		zc_internal_error(__FILE__, __LINE__, "a function with an OpenMP region reached the interpreter before outlining");

	/* Finds the entry function; a missing or undefined one is a start failure. */
	entry_name = options->entry;
	if (entry_name == NULL)
		entry_name = "main";

	entry_number = ir_symbol_find(module, entry_name);
	if (entry_number == IR_NONE) {
		report_start_error(module, "no entry function", entry_name);
		return -1;
	}

	entry_symbol = ir_symbol_at(module, entry_number);
	entry = entry_symbol->func;
	if (entry_symbol->kind != IR_SYM_FUNCTION || entry == NULL) {
		report_start_error(module, "entry is not a defined function", entry_name);
		return -1;
	}

	/* Sets up the run: the limits, the address cursors and the region list. */
	memset(&interp, 0, sizeof(interp));
	interp.module = module;
	interp.result = result;
	interp.step_limit = options->step_limit;
	if (interp.step_limit == 0)
		interp.step_limit = DEFAULT_STEP_LIMIT;

	interp.depth_limit = options->depth_limit;
	if (interp.depth_limit == 0)
		interp.depth_limit = DEFAULT_DEPTH_LIMIT;

	interp.memory_limit = options->memory_limit;
	if (interp.memory_limit == 0)
		interp.memory_limit = DEFAULT_MEMORY_LIMIT;

	/* The OpenMP settings: the largest team is omp_team (1 at least), and a region asks for that many by default. */
	interp.omp_limit = 1;
	if (options->omp_team > 1)
		interp.omp_limit = (int32_t)options->omp_team;

	if (options->omp_team > 0x7fffffffU)
		interp.omp_limit = 0x7fffffff;

	interp.omp_nthreads = interp.omp_limit;
	interp.omp_max_active_levels = INTERP_OMP_MAX_ACTIVE_LEVELS;
	interp.omp_dyn = 0;
	interp.omp_sched_kind = 1;
	interp.omp_sched_chunk = 0;
	interp.omp_ws_count = 0;
	interp.omp_ws_given = 0;

	interp.function_next = ADDRESS_FUNCTIONS;
	interp.global_next = ADDRESS_GLOBALS;
	interp.stack_top = ADDRESS_STACK;
	interp.pointer_type = ir_pointer_type(module);
	interp.pointer_size = module->target->size[ZC_CT_POINTER];
	interp.long_width = module->target->size[ZC_CT_LONG] * 8;
	interp.big_endian = module->target->big_endian;
	if (interp.pointer_size == 4) {
		interp.heap_next = ADDRESS_HEAP_32;
		interp.aux_start = ADDRESS_AUX_32;
		interp.address_limit = ADDRESS_LIMIT_32;
	} else {
		interp.heap_next = ADDRESS_HEAP_64;
		interp.aux_start = ADDRESS_AUX_64;
		interp.address_limit = UINT64_MAX;
	}

	interp.aux_next = interp.aux_start;
	zc_vec_init(&interp.regions, sizeof(struct interp_region *));

	/* Places the functions, the global objects and their relocations. */
	layout = interp_layout(&interp);
	if (layout != 0) {
		interp_release(&interp);
		return -1;
	}

	/* Builds the argv block the entry may read. */
	argc = options->argc;
	argv = options->argv;
	if (argv == NULL || argc < 0)
		argc = 0;

	argv_status = build_argv(&interp, argc, argv, &argv_address);
	if (argv_status != 0) {
		interp_release(&interp);
		return 0;
	}

	/* Gives the entry its parameters: argc first, then the argv address, then zeros. */
	param_count = (unsigned)entry->params.count;
	args = zc_xcalloc((size_t)param_count + 1, sizeof(uint64_t));
	fargs = zc_xcalloc((size_t)param_count + 1, sizeof(struct zc_fp));
	for (index = 0;
	     index < param_count;
	     index++) {
		param = zc_vec_at(&entry->params, index);
		if (param->type == IR_BLK)
			continue;

		if (index == 0)
			args[index] = (uint64_t)(int64_t)argc;
		else if (index == 1)
			args[index] = argv_address;
	}

	/* Starts the entry, then runs until it returns; a nonzero status means the run stopped first. */
	memset(&fvalue, 0, sizeof(fvalue));
	value = 0;
	status = interp_call(&interp, entry, args, fargs, NULL, NULL, &value, &fvalue);
	free(args);
	free(fargs);
	if (status == 0)
		status = interp_run(&interp);

	/* A run that stopped leaves its frames behind; drops them from the innermost out. */
	while (interp.frame != NULL) {
		frame = interp.frame;
		interp.frame = frame->caller;
		frame_leave(&interp, frame);
	}

	/* The entry returned: the exit code is its integer result, or 0 for void. */
	if (status == 0) {
		result->status = IR_INTERP_EXIT;
		result->exit_code = 0;
		returns_integer = ir_type_is_int(entry->ret_type);
		if (returns_integer)
			result->exit_code = (int)(int64_t)zc_int_wrap(value, 32, 1);
	}

	/* Frees what the run allocated. */
	interp_release(&interp);

	/* Succeeded: the program ran, whatever its status. */
	return 0;
}

/*
 * Frees the output of a result.
 */
void
ir_interp_result_free(
	struct ir_interp_result *result)
{
	/* The output buffer is the only thing a result owns. */
	zc_buf_free(&result->output);
}

/* Writes the diagnostic of a module that cannot be started, if it has a sink. */
static void
report_start_error(
	const struct ir_module *module,
	const char *reason,
	const char *name)
{
	/* A module without a diagnostic sink is told only by the -1 result. */
	if (module->diag == NULL)
		return;

	zc_error(module->diag, NULL, "interpreter: %s %s", reason, name);
}

/* Releases every region and table of a finished run. */
static void
interp_release(
	struct interp *interp)
{
	size_t index;
	struct interp_region **regions;

	/* Frees each region. */
	regions = interp->regions.items;
	for (index = 0;
	     index < interp->regions.count;
	     index++)
		region_release(regions[index]);

	/* Frees the lists. */
	zc_vec_free(&interp->regions);
	free(interp->symbol_base);
	interp->symbol_base = NULL;
}

/* Frees one region and its bytes. */
static void
region_release(
	struct interp_region *region)
{
	/* The bytes of a function or a freed block are already NULL. */
	free(region->bytes);
	free(region);
}

/*
 * Places the functions and the global objects in the address space, copies
 * the objects' initial bytes and writes the relocated pointers.
 *
 * A function takes a 16-byte region of its own whose base is the function's
 * address.  An object takes a region aligned to its alignment (at least 16)
 * holding a copy of its image.  An undefined object cannot be run and is
 * reported, except the runtime's ABI mark, which is a read-only byte of 0.
 */
static int
interp_layout(
	struct interp *interp)
{
	const struct ir_module *module;
	const struct ir_symbol *symbol;
	const struct ir_data_reloc *reloc;
	struct interp_region *region;
	uint32_t symbol_count;
	uint32_t index;
	size_t reloc_index;
	size_t copy_size;
	uint64_t align;
	uint64_t base;
	uint64_t value;
	uint64_t object_size;
	unsigned pointer_size;
	int power_of_two;
	int builtin_object;

	module = interp->module;
	symbol_count = ir_symbol_count(module);
	pointer_size = module->target->size[ZC_CT_POINTER];

	/* One address slot per symbol; one extra so that an empty module still has a table. */
	interp->symbol_base = zc_xcalloc((size_t)symbol_count + 1, sizeof(uint64_t));

	/* Places each symbol's region in symbol order. */
	for (index = 0;
	     index < symbol_count;
	     index++) {
		symbol = ir_symbol_at(module, index);

		/* A function's address is the base of its own small region. */
		if (symbol->kind == IR_SYM_FUNCTION) {
			base = interp->function_next;
			if (base + FUNCTION_REGION_SIZE >= ADDRESS_GLOBALS) {
				report_start_error(module, "too many functions at", symbol->name);
				return -1;
			}

			region = region_new(interp, REGION_FUNCTION, base, FUNCTION_REGION_SIZE);
			region->owner = index;
			interp->symbol_base[index] = base;
			interp->function_next = base + FUNCTION_REGION_SIZE + REGION_GAP;
			continue;
		}

		/* The runtime's ABI mark is the one object without an image that can be run: a read-only byte of 0. */
		builtin_object = 0;
		if (symbol->data == NULL) {
			if (strcmp(symbol->name, INTERP_ABI_MARK) != 0) {
				report_start_error(module, "undefined object", symbol->name);
				return -1;
			}

			builtin_object = 1;
			object_size = 1;
		} else {
			object_size = symbol->size;
		}

		/* The object's region is aligned to its alignment, and to 16 at least. */
		align = symbol->align;
		power_of_two = zc_is_power_of_two(align);
		if (align < 16 || power_of_two == 0)
			align = 16;

		base = zc_align_up(interp->global_next, align);
		if (base == 0 || base + object_size + REGION_GAP >= ADDRESS_STACK) {
			report_start_error(module, "globals too large at", symbol->name);
			return -1;
		}

		/* Copies the initial image; an empty image is zero-filled. */
		region = region_new(interp, REGION_GLOBAL, base, object_size);
		region->owner = index;
		region->read_only = symbol->read_only;
		if (builtin_object) {
			region->read_only = 1;
		} else {
			copy_size = symbol->data->bytes.length;
			if (copy_size > symbol->size)
				copy_size = (size_t)symbol->size;

			if (copy_size > 0)
				memcpy(region->bytes, symbol->data->bytes.data, copy_size);
		}

		interp->symbol_base[index] = base;
		interp->global_next = base + object_size + REGION_GAP;
	}

	/* Writes each relocated pointer once every symbol has an address. */
	for (index = 0;
	     index < symbol_count;
	     index++) {
		symbol = ir_symbol_at(module, index);
		if (symbol->kind != IR_SYM_OBJECT || symbol->data == NULL)
			continue;

		if (symbol->data->relocs.count == 0)
			continue;

		region = region_find(interp, interp->symbol_base[index]);
		if (region == NULL) {
			report_start_error(module, "relocation in an empty object", symbol->name);
			return -1;
		}

		for (reloc_index = 0;
		     reloc_index < symbol->data->relocs.count;
		     reloc_index++) {
			reloc = zc_vec_at(&symbol->data->relocs, reloc_index);
			if (reloc->offset + pointer_size > region->size) {
				report_start_error(module, "relocation outside object", symbol->name);
				return -1;
			}

			if (reloc->symbol >= symbol_count) {
				report_start_error(module, "relocation names a missing symbol in", symbol->name);
				return -1;
			}

			/* The pointer is the target symbol's address plus the addend. */
			value = zc_int_wrap(interp->symbol_base[reloc->symbol] + (uint64_t)reloc->addend, pointer_size * 8, 0);
			zc_put_endian(region->bytes + reloc->offset, value, pointer_size, interp->big_endian);
		}
	}

	/* Succeeded: every symbol has an address. */
	return 0;
}

/*
 * Returns the position of the first region whose base is at least address.
 */
static size_t
region_lower_bound(
	const struct interp *interp,
	uint64_t address)
{
	struct interp_region *const *regions;
	size_t low;
	size_t high;
	size_t middle;

	/* Binary search over the regions, which are sorted by base. */
	regions = interp->regions.items;
	low = 0;
	high = interp->regions.count;
	while (low < high) {
		middle = low + (high - low) / 2;
		if (regions[middle]->base < address)
			low = middle + 1;
		else
			high = middle;
	}

	/* The first position that is not below address. */
	return low;
}

/*
 * Creates a memory region and inserts it in base order.
 *
 * The bytes are zero-filled; a function has none.  The caller keeps the
 * regions apart.
 */
static struct interp_region *
region_new(
	struct interp *interp,
	unsigned kind,
	uint64_t base,
	uint64_t size)
{
	struct interp_region *region;
	struct interp_region **regions;
	size_t position;
	size_t count;

	/* Allocates the region and its bytes. */
	region = zc_xcalloc(1, sizeof(*region));
	region->base = base;
	region->size = size;
	region->kind = kind;
	region->live = 1;
	if (kind != REGION_FUNCTION)
		region->bytes = zc_xcalloc((size_t)size, 1);

	/* Opens a hole at the right position in the sorted list and fills it. */
	position = region_lower_bound(interp, base);
	count = interp->regions.count;
	zc_vec_push(&interp->regions);
	regions = interp->regions.items;
	if (position < count)
		memmove(&regions[position + 1], &regions[position], (count - position) * sizeof(regions[0]));

	regions[position] = region;

	/* Succeeded: the new region. */
	return region;
}

/*
 * Finds the region that holds address (binary search), or NULL.
 */
static struct interp_region *
region_find(
	struct interp *interp,
	uint64_t address)
{
	struct interp_region *const *regions;
	struct interp_region *candidate;
	size_t position;

	/* The candidate is the region at the address itself or the one just before. */
	regions = interp->regions.items;
	position = region_lower_bound(interp, address);
	candidate = NULL;
	if (position < interp->regions.count && regions[position]->base == address)
		candidate = regions[position];
	else if (position > 0)
		candidate = regions[position - 1];

	/* No region starts at or below the address. */
	if (candidate == NULL)
		return NULL;

	/* An address in a gap, or past the last region, belongs to no region. */
	if (address - candidate->base >= candidate->size)
		return NULL;

	/* Succeeded: the region holding the address. */
	return candidate;
}

/*
 * Removes and frees every region whose base is in [low, high).
 */
static void
regions_remove_from(
	struct interp *interp,
	uint64_t low,
	uint64_t high)
{
	struct interp_region **regions;
	size_t first;
	size_t last;
	size_t index;
	size_t count;

	/* The doomed regions are one run of the sorted list. */
	first = region_lower_bound(interp, low);
	last = region_lower_bound(interp, high);
	if (last <= first)
		return;

	/* Frees them and closes the hole. */
	regions = interp->regions.items;
	for (index = first;
	     index < last;
	     index++)
		region_release(regions[index]);

	count = interp->regions.count;
	memmove(&regions[first], &regions[last], (count - last) * sizeof(regions[0]));
	zc_vec_truncate(&interp->regions, count - (last - first));
}

/*
 * Checks an access against a live region and returns its bytes.
 *
 * Returns ACCESS_OK with *bytes at the address, or what is wrong with it:
 * outside every region or across the end of one, in a freed block, or a
 * write to read-only memory.  An access of size 0 is always fine.
 */
static int
region_access(
	struct interp *interp,
	uint64_t address,
	uint64_t size,
	int is_write,
	unsigned char **bytes)
{
	struct interp_region *region;
	uint64_t offset;

	/* An empty access touches nothing. */
	*bytes = NULL;
	if (size == 0)
		return ACCESS_OK;

	/* The whole access must fall inside one region. */
	region = region_find(interp, address);
	if (region == NULL)
		return ACCESS_OUT_OF_BOUNDS;

	offset = address - region->base;
	if (size > region->size - offset)
		return ACCESS_OUT_OF_BOUNDS;

	/* A function has no bytes to read or write. */
	if (region->kind == REGION_FUNCTION)
		return ACCESS_OUT_OF_BOUNDS;

	/* A freed block stays in the list so that this use is reported. */
	if (region->live == 0)
		return ACCESS_FREED;

	/* A const object cannot be written. */
	if (is_write && region->read_only)
		return ACCESS_READ_ONLY;

	/* Succeeded: the bytes at the address. */
	*bytes = region->bytes + offset;
	return ACCESS_OK;
}

/*
 * Takes size bytes of the stack aligned to align and makes a region of them.
 *
 * Returns 0 and the region's base, or 1 when the run stopped because the
 * stack or the memory limit was reached.
 */
static int
stack_alloc(
	struct interp *interp,
	uint64_t size,
	unsigned align,
	uint64_t *base)
{
	struct interp_region *region;
	uint64_t place;
	uint64_t end;
	uint64_t used;
	int power_of_two;

	/* A region is aligned to its alignment and to 16 at least. */
	power_of_two = zc_is_power_of_two(align);
	if (align < 16 || power_of_two == 0)
		align = 16;

	/* Refuses a block that cannot fit before it is computed with. */
	if (size > interp->memory_limit)
		return run_limit(interp, "memory limit exceeded");

	place = zc_align_up(interp->stack_top, align);
	end = place + size;
	if (place == 0 || end + REGION_GAP > ADDRESS_ARGV)
		return run_limit(interp, "stack exhausted");

	/* The stack's depth and the live heap together stay under the memory limit. */
	used = interp->heap_live + (end - ADDRESS_STACK);
	if (used > interp->memory_limit)
		return run_limit(interp, "memory limit exceeded");

	/* Makes the region and moves the stack top past it and its gap. */
	region = region_new(interp, REGION_STACK, place, size);
	region->owner = interp->depth;
	interp->stack_top = end + REGION_GAP;
	*base = place;

	/* Succeeded: the block is ready. */
	return 0;
}

/*
 * Places the slots of a new frame by their scopes, so that objects of scopes
 * that are not inside each other share bytes, and makes one region for all of
 * them.  A program that uses an object after its scope has ended then reads
 * what another one wrote there, as the compiled code would.
 *
 * Returns 0, or 1 when the run stopped because the stack or the memory limit
 * was reached.
 */
static int
frame_share_slots(
	struct interp *interp,
	struct interp_frame *frame)
{
	const struct ir_func *func;
	const struct ir_slot *slot;
	struct ir_frame_object *objects;
	uint64_t end;
	uint64_t base;
	uint32_t count;
	uint32_t index;
	unsigned align;
	int stopped;

	func = frame->func;
	count = (uint32_t)func->slots.count;
	if (count == 0)
		return 0;

	/* Describes each slot to the placement the code generator uses too. */
	objects = zc_xcalloc(count, sizeof(*objects));
	for (index = 0; index < count; index++) {
		slot = zc_vec_at(&func->slots, index);
		objects[index].size = slot->size;
		objects[index].align = slot->align;
		objects[index].scope = slot->scope;
	}

	end = ir_frame_place(objects, count, func->scopes.items, (uint32_t)func->scopes.count, 0, &align);

	/* One region holds every slot, so their addresses are offsets from its base. */
	stopped = stack_alloc(interp, end, align, &base);
	if (stopped != 0) {
		free(objects);
		return 1;
	}

	for (index = 0; index < count; index++)
		frame->slot_bases[index] = base + objects[index].offset;

	free(objects);

	/* Succeeded: every slot has its address. */
	return 0;
}

/*
 * Makes a variable-argument region of size bytes at the top of that area.
 *
 * Returns 0, or 1 when the run stopped for want of address space.
 */
static int
aux_alloc(
	struct interp *interp,
	uint64_t size,
	struct interp_region **region)
{
	uint64_t place;

	/* The area is far above anything else, so only a huge request can fail. */
	if (size > interp->memory_limit)
		return run_limit(interp, "memory limit exceeded");

	place = zc_align_up(interp->aux_next, 16);
	if (place == 0 || place > interp->address_limit || size + REGION_GAP > interp->address_limit - place)
		return run_limit(interp, "memory limit exceeded");

	/* Makes the region owned by the current call and moves the top past it. */
	*region = region_new(interp, REGION_VARARG, place, size);
	(*region)->owner = interp->depth;
	interp->aux_next = place + size + REGION_GAP;

	/* Succeeded: the region is ready. */
	return 0;
}

/*
 * Ends the run with a status and a message naming where it happened.
 *
 * The message is "<prefix>: <reason> in <function> at <file>:<line>:<column>",
 * or "... at b<block>.<instruction>" when the instruction has no location.
 * Returns 1, the value every function passes up while the run unwinds.
 */
static int
stop_run(
	struct interp *interp,
	enum ir_interp_status status,
	const char *prefix,
	const char *reason)
{
	struct zc_buf text;
	const struct interp_frame *frame;
	const struct ir_inst *inst;
	const struct ir_symbol *symbol;
	struct ir_interp_result *result;
	size_t length;

	/* Writes the first line of the message. */
	zc_buf_init(&text);
	zc_buf_printf(&text, "%s: %s", prefix, reason);

	/* Names the function and the place when a call is running. */
	frame = interp->frame;
	inst = interp->current_inst;
	if (frame != NULL && frame->func != NULL) {
		symbol = ir_symbol_at(interp->module, frame->func->symbol);
		zc_buf_printf(&text, " in %s", symbol->name);

		if (inst != NULL && inst->loc.file != NULL && inst->loc.line != 0 && inst->loc.column != 0)
			zc_buf_printf(&text, " at %s:%lu:%lu", inst->loc.file, inst->loc.line, inst->loc.column);
		else if (inst != NULL && inst->loc.file != NULL && inst->loc.line != 0)
			zc_buf_printf(&text, " at %s:%lu", inst->loc.file, inst->loc.line);
		else
			zc_buf_printf(&text, " at b%lu.%lu", (unsigned long)frame->block_index, (unsigned long)frame->inst_index);
	}

	/* Stores the message, cut to the result's fixed room, and the status. */
	result = interp->result;
	length = text.length;
	if (length >= sizeof(result->message))
		length = sizeof(result->message) - 1;

	memcpy(result->message, text.data, length);
	result->message[length] = '\0';
	result->status = status;
	zc_buf_free(&text);

	/* Marks the run ended; everything above returns 1 from here. */
	interp->stopped = 1;

	/* Reports that the run stopped. */
	return 1;
}

/*
 * Ends the run because a step, depth, memory or output limit was reached.
 */
static int
run_limit(
	struct interp *interp,
	const char *reason)
{
	int stopped;

	/* A limit is its own status; the message tells which. */
	stopped = stop_run(interp, IR_INTERP_LIMIT, "limit", reason);

	/* Reports that the run stopped. */
	return stopped;
}

/*
 * Ends the run with a trap: the program did something undefined.
 *
 * inst, when given, is the instruction to name; otherwise the one being run.
 */
static int
trap(
	struct interp *interp,
	const struct ir_inst *inst,
	const char *reason)
{
	int stopped;

	/* Names the instruction the caller found at fault. */
	if (inst != NULL)
		interp->current_inst = inst;

	stopped = stop_run(interp, IR_INTERP_TRAP, "trap", reason);

	/* Reports that the run stopped. */
	return stopped;
}

/*
 * Ends the run with a trap whose reason ends in a name ("undefined function f").
 */
static int
trap_named(
	struct interp *interp,
	const struct ir_inst *inst,
	const char *reason,
	const char *name)
{
	struct zc_buf text;
	int stopped;

	/* Builds "<reason> <name>" with a NUL and traps with it. */
	zc_buf_init(&text);
	zc_buf_printf(&text, "%s %s", reason, name);
	zc_buf_putc(&text, 0);
	stopped = trap(interp, inst, (const char *)text.data);
	zc_buf_free(&text);

	/* Reports that the run stopped. */
	return stopped;
}

/*
 * Ends the run with the trap that a failed region_access names.
 */
static int
trap_access(
	struct interp *interp,
	const struct ir_inst *inst,
	int code,
	int is_write)
{
	const char *reason;
	int stopped;

	/* Chooses the reason from what the check found. */
	switch (code) {
	case ACCESS_FREED:
		reason = "use after free";
		break;

	case ACCESS_READ_ONLY:
		reason = "store to read-only";
		break;

	default:
		if (is_write)
			reason = "store out of bounds";
		else
			reason = "load out of bounds";

		break;
	}

	stopped = trap(interp, inst, reason);

	/* Reports that the run stopped. */
	return stopped;
}

/*
 * Returns the width in bits of an integer type; an address is 64 bits.
 */
static unsigned
type_width(
	enum ir_type type)
{
	/* The integer types carry their width; any other type is held as 64 bits. */
	switch (type) {
	case IR_I8:
		return 8;

	case IR_I16:
		return 16;

	case IR_I32:
		return 32;

	default:
		break;
	}

	/* I64 and the types that are not integers. */
	return 64;
}

/*
 * Returns the floating format of a floating type.
 */
static enum zc_fp_format
type_format(
	enum ir_type type)
{
	/* F80 is the x87 extended format, F128 is binary128. */
	switch (type) {
	case IR_F32:
		return ZC_FP_BINARY32;

	case IR_F80:
		return ZC_FP_X87_80;

	case IR_F128:
		return ZC_FP_BINARY128;

	default:
		break;
	}

	/* F64 and anything that is not floating. */
	return ZC_FP_BINARY64;
}

/*
 * Returns an integer operand's value.
 *
 * A register holds its value already cut to its type; an immediate is cut to
 * the width of type; a symbol address is the symbol's base plus the offset.
 */
static uint64_t
operand_value(
	const struct interp_frame *frame,
	const struct ir_module *module,
	const struct interp *interp,
	const struct ir_operand *operand,
	enum ir_type type)
{
	uint64_t value;
	uint32_t symbol_count;

	/* Reads the operand by what kind of operand it is. */
	switch (operand->kind) {
	case IR_OPD_VREG:
		if (operand->u.vreg == 0 || operand->u.vreg > frame->func->vreg_count)
			zc_internal_error(__FILE__, __LINE__, "register out of range");

		/* Succeeded: the register's value. */
		return frame->vregs[operand->u.vreg];

	case IR_OPD_IMM:
		/* Succeeded: the immediate's bits at the instruction's width. */
		value = zc_int_wrap(operand->u.imm, type_width(type), 0);
		return value;

	case IR_OPD_GLOBAL:
		symbol_count = ir_symbol_count(module);
		if (operand->u.global.symbol >= symbol_count)
			zc_internal_error(__FILE__, __LINE__, "symbol out of range");

		/* Succeeded: the symbol's address plus the offset, wrapped to the address width. */
		value = interp->symbol_base[operand->u.global.symbol] + (uint64_t)operand->u.global.offset;
		value = zc_int_wrap(value, type_width(type), 0);
		return value;

	default:
		break;
	}

	/* A missing operand reads as 0. */
	return 0;
}

/*
 * Returns a floating operand's value; a floating operand is always a register.
 */
static void
operand_fvalue(
	const struct interp_frame *frame,
	const struct ir_operand *operand,
	struct zc_fp *value)
{
	/* A register holds a value already rounded to its format. */
	if (operand->kind == IR_OPD_VREG) {
		if (operand->u.vreg == 0 || operand->u.vreg > frame->func->vreg_count)
			zc_internal_error(__FILE__, __LINE__, "register out of range");

		*value = frame->fvals[operand->u.vreg];
		return;
	}

	/* Anything else reads as positive zero. */
	memset(value, 0, sizeof(*value));
	value->kind = ZC_FP_ZERO;
}

/*
 * Reads an integer operand in the frame that is running.
 */
static uint64_t
get_int(
	struct interp *interp,
	const struct interp_frame *frame,
	const struct ir_operand *operand,
	enum ir_type type)
{
	uint64_t value;

	/* Reads the operand with the interpreter's own module and addresses. */
	value = operand_value(frame, interp->module, interp, operand, type);

	/* The operand's value. */
	return value;
}

/*
 * Stores an integer result in a register, cut to the register's width.
 */
static void
frame_set_int(
	struct interp_frame *frame,
	ir_vreg vreg,
	enum ir_type type,
	uint64_t value)
{
	/* An instruction without a result register writes nothing. */
	if (vreg == 0)
		return;

	if (vreg > frame->func->vreg_count)
		zc_internal_error(__FILE__, __LINE__, "register out of range");

	/* The register keeps the value zero-extended from its width. */
	frame->vregs[vreg] = zc_int_wrap(value, type_width(type), 0);
}

/*
 * Stores a floating result in a register.
 */
static void
frame_set_float(
	struct interp_frame *frame,
	ir_vreg vreg,
	const struct zc_fp *value)
{
	/* An instruction without a result register writes nothing. */
	if (vreg == 0)
		return;

	if (vreg > frame->func->vreg_count)
		zc_internal_error(__FILE__, __LINE__, "register out of range");

	/* The register keeps the value as the instruction computed it. */
	frame->fvals[vreg] = *value;
}

/*
 * Starts one call of an IR function: makes its frame, binds the arguments and
 * makes the frame the one that runs next.
 *
 * args and fargs hold the argument values by position (floating ones in
 * fargs).  call is the calling instruction's description, or NULL for the
 * entry, in which case there is one value per parameter and the result goes
 * to *result and *fresult when the entry returns.  A call from an IR function
 * puts its result in the calling instruction's register when it returns.
 * The calls do not nest on the host's stack: the frames are a chain on the
 * heap and interp_run moves between them.  Returns 0, or 1 when the run
 * stopped.
 */
static int
interp_call(
	struct interp *interp,
	const struct ir_func *func,
	const uint64_t *args,
	const struct zc_fp *fargs,
	const struct ir_call *call,
	struct interp_frame *caller,
	uint64_t *result,
	struct zc_fp *fresult)
{
	struct interp_frame *frame;
	const struct ir_slot *slot;
	uint32_t slot_count;
	uint32_t slot_index;
	unsigned supplied;
	unsigned params;
	uint64_t base;
	int stopped;

	/* Stops a call chain that is too deep. */
	if (interp->depth >= interp->depth_limit)
		return run_limit(interp, "call depth limit exceeded");

	/* Starts a frame: registers, slot addresses and the marks to unwind to. */
	frame = zc_xcalloc(1, sizeof(*frame));
	frame->func = func;
	frame->caller = caller;
	frame->call = call;
	frame->call_inst = interp->current_inst;
	frame->result_out = result;
	frame->fresult_out = fresult;
	frame->stack_mark = interp->stack_top;
	frame->aux_mark = interp->aux_next;
	if (caller != NULL) {
		/* A callee runs in the thread of its caller. */
		frame->omp_thread = caller->omp_thread;
		frame->omp_team_size = caller->omp_team_size;
		frame->omp_level = caller->omp_level;
		frame->omp_active_level = caller->omp_active_level;
		frame->omp_active_at = caller->omp_active_at;
		frame->omp_active_thread = caller->omp_active_thread;
		frame->omp_active_size = caller->omp_active_size;
	} else {
		/* The entry is the one thread of the initial team. */
		frame->omp_team_size = 1;
		frame->omp_active_size = 1;
	}

	frame->vregs = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(uint64_t));
	frame->fvals = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(struct zc_fp));
	slot_count = (uint32_t)func->slots.count;
	frame->slot_bases = zc_xcalloc((size_t)slot_count + 1, sizeof(uint64_t));
	interp->depth++;

	/* A function that shares its slots is run with the layout its compiled frame has. */
	if ((func->passes & IR_PASS_SLOT_SHARE) != 0) {
		stopped = frame_share_slots(interp, frame);
		if (stopped != 0) {
			frame_leave(interp, frame);
			return 1;
		}
	} else {
		/* Makes a region on the stack for each of the function's slots. */
		for (slot_index = 0;
		     slot_index < slot_count;
		     slot_index++) {
			slot = zc_vec_at(&func->slots, slot_index);
			stopped = stack_alloc(interp, slot->size, slot->align, &base);
			if (stopped != 0) {
				frame_leave(interp, frame);
				return 1;
			}

			frame->slot_bases[slot_index] = base;
		}
	}

	/* Binds the arguments: scalars to their registers, aggregates into their slots. */
	params = (unsigned)func->params.count;
	supplied = params;
	if (call != NULL)
		supplied = call->arg_count;

	stopped = interp_bind_params(interp, frame, args, fargs, supplied);
	if (stopped != 0) {
		frame_leave(interp, frame);
		return 1;
	}

	/* Makes the area of the "..." arguments when the function takes them. */
	if (func->variadic && supplied > params && call != NULL) {
		stopped = interp_setup_vararg(interp, frame, call, args, fargs, params);
		if (stopped != 0) {
			frame_leave(interp, frame);
			return 1;
		}
	}

	/* The new frame runs from the start of its entry block. */
	interp->frame = frame;

	/* Succeeded: the call is entered. */
	return 0;
}

/*
 * Drops a frame: its regions, the addresses it took from the stack and from
 * the variable-argument area, and its arrays.
 */
static void
frame_leave(
	struct interp *interp,
	struct interp_frame *frame)
{
	/* Gives the frame's addresses back for the next call to reuse. */
	regions_remove_from(interp, frame->stack_mark, ADDRESS_ARGV);
	regions_remove_from(interp, frame->aux_mark, UINT64_MAX);
	interp->stack_top = frame->stack_mark;
	interp->aux_next = frame->aux_mark;
	interp->depth--;

	/* Frees what the frame owns. */
	free(frame->vregs);
	free(frame->fvals);
	free(frame->slot_bases);
	free(frame);
}

/*
 * Finishes the running frame, which has executed a return: copies an
 * aggregate result to the caller's object, passes a scalar result to the
 * calling instruction's register (or to the entry's result), drops the frame
 * and makes the caller the running frame again.
 *
 * Returns 0, or 1 when the run stopped.
 */
static int
interp_return(
	struct interp *interp,
	struct interp_frame *frame)
{
	struct interp_frame *caller;
	const struct ir_call *call;
	const struct ir_inst *inst;
	unsigned char *bytes;
	unsigned char *source_bytes;
	uint64_t destination;
	int checked;
	int integer_result;
	int floating_result;

	caller = frame->caller;
	call = frame->call;
	inst = frame->call_inst;

	/* An aggregate result is copied to the caller's object before the frame's memory goes. */
	if (frame->func->ret_type == IR_BLK && call != NULL && call->ret_type == IR_BLK && caller != NULL) {
		destination = get_int(interp, caller, &call->ret_address, interp->pointer_type);
		checked = region_access(interp, frame->return_value, frame->func->ret_agg->size, 0, &source_bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, NULL, checked, 0);

		checked = region_access(interp, destination, frame->func->ret_agg->size, 1, &bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, NULL, checked, 1);

		if (frame->func->ret_agg->size > 0)
			memmove(bytes, source_bytes, (size_t)frame->func->ret_agg->size);
	}

	/* The entry's result goes where the caller of the run asked. */
	if (caller == NULL) {
		if (frame->result_out != NULL)
			*frame->result_out = frame->return_value;

		if (frame->fresult_out != NULL)
			*frame->fresult_out = frame->return_fvalue;
	} else if (call != NULL && inst != NULL) {
		/* A scalar result goes in the register of the calling instruction. */
		integer_result = ir_type_is_int(call->ret_type);
		floating_result = ir_type_is_float(call->ret_type);
		if (integer_result)
			frame_set_int(caller, inst->result, call->ret_type, frame->return_value);
		else if (floating_result)
			frame_set_float(caller, inst->result, &frame->return_fvalue);
	}

	/* The caller runs again from the instruction after its call. */
	interp->frame = caller;
	interp->current_inst = inst;
	frame_leave(interp, frame);

	/* Succeeded: the frame is finished. */
	return 0;
}

/*
 * Runs the frames until the entry function returns or the run stops.
 *
 * Each turn runs the innermost frame's current block; a call makes a new
 * frame innermost, a return makes the caller innermost, and a branch moves
 * the frame to its next block.  Returns 0 after the entry returned, or 1 when
 * the run stopped.
 */
static int
interp_run(
	struct interp *interp)
{
	struct interp_frame *frame;
	uint32_t next_block;
	uint32_t block_count;
	int returned;
	int stopped;

	/* Runs until no frame is left. */
	while (interp->frame != NULL) {
		frame = interp->frame;
		next_block = 0;
		returned = 0;
		stopped = interp_block(interp, frame, &next_block, &returned);
		if (stopped != 0)
			return 1;

		/* A call made a new frame innermost: run it next. */
		if (interp->frame != frame)
			continue;

		/* A return finishes the frame. */
		if (returned) {
			stopped = interp_return(interp, frame);
			if (stopped != 0)
				return 1;

			continue;
		}

		/* A branch moves on to the named block. */
		block_count = ir_block_count(frame->func);
		if (next_block >= block_count)
			return trap(interp, NULL, "branch to a missing block");

		frame->block_index = next_block;
		frame->inst_index = 0;
	}

	/* Succeeded: the entry returned. */
	return 0;
}

/*
 * Gives the callee's parameters their values: a scalar goes in its register,
 * an aggregate is copied into the parameter's slot (passing by value).
 *
 * Returns 0, or 1 when the run stopped.
 */
static int
interp_bind_params(
	struct interp *interp,
	struct interp_frame *frame,
	const uint64_t *args,
	const struct zc_fp *fargs,
	unsigned supplied)
{
	const struct ir_param *param;
	struct zc_fp rounded;
	unsigned index;
	unsigned params;
	unsigned char *source;
	unsigned char *destination;
	int checked;
	int is_integer;
	int is_floating;

	/* Binds each parameter that the caller supplied; the others stay zero. */
	params = (unsigned)frame->func->params.count;
	for (index = 0;
	     index < params;
	     index++) {
		if (index >= supplied)
			break;

		param = zc_vec_at(&frame->func->params, index);
		is_integer = ir_type_is_int(param->type);
		is_floating = ir_type_is_float(param->type);

		/* An integer parameter takes the value cut to its width. */
		if (is_integer) {
			frame_set_int(frame, param->vreg, param->type, args[index]);
			continue;
		}

		/* A floating parameter takes the value rounded to its format. */
		if (is_floating) {
			rounded = fargs[index];
			zc_fp_round(&rounded, type_format(param->type));
			frame_set_float(frame, param->vreg, &rounded);
			continue;
		}

		/* An aggregate is copied from the caller's object into the parameter's own slot. */
		if (param->type != IR_BLK || param->agg == NULL)
			continue;

		checked = region_access(interp, args[index], param->agg->size, 0, &source);
		if (checked != ACCESS_OK)
			return trap_access(interp, NULL, checked, 0);

		checked = region_access(interp, frame->slot_bases[param->slot], param->agg->size, 1, &destination);
		if (checked != ACCESS_OK)
			return trap_access(interp, NULL, checked, 1);

		if (param->agg->size > 0)
			memmove(destination, source, (size_t)param->agg->size);
	}

	/* Succeeded: the parameters are bound. */
	return 0;
}

/*
 * Lays out the "..." arguments of a call in a region of 16-byte cells.
 *
 * A scalar takes one cell (an integer little endian, a floating value as its
 * object bytes); an aggregate takes its size rounded up to 16.  Returns 0, or
 * 1 when the run stopped.
 */
static int
interp_setup_vararg(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_call *call,
	const uint64_t *args,
	const struct zc_fp *fargs,
	unsigned params)
{
	struct interp_region *region;
	const struct ir_call_arg *arg;
	unsigned index;
	uint64_t total;
	uint64_t offset;
	uint64_t cell;
	unsigned char *source;
	unsigned char object[16];
	int checked;
	int stopped;
	int is_integer;
	int is_floating;

	/* Adds up the cells so that the region can be made at its full size. */
	total = 0;
	for (index = params;
	     index < call->arg_count;
	     index++) {
		arg = &call->args[index];
		cell = 16;
		if (arg->type == IR_BLK && arg->agg != NULL)
			cell = zc_align_up(arg->agg->size, 16);

		total += cell;
	}

	/* Makes the region owned by this call. */
	stopped = aux_alloc(interp, total, &region);
	if (stopped != 0)
		return 1;

	/* Writes each argument into its cell. */
	offset = 0;
	for (index = params;
	     index < call->arg_count;
	     index++) {
		arg = &call->args[index];
		is_integer = ir_type_is_int(arg->type);
		is_floating = ir_type_is_float(arg->type);

		if (is_integer) {
			/* An integer fills the cell's first 8 bytes. */
			zc_put_le(region->bytes + offset, args[index], 8);
			offset += 16;
		} else if (is_floating) {
			/* A floating value is written as its object bytes. */
			memset(object, 0, sizeof(object));
			zc_fp_encode(&fargs[index], type_format(arg->type), object);
			memcpy(region->bytes + offset, object, 16);
			offset += 16;
		} else if (arg->agg != NULL) {
			/* An aggregate is copied from the caller's object. */
			checked = region_access(interp, args[index], arg->agg->size, 0, &source);
			if (checked != ACCESS_OK)
				return trap_access(interp, NULL, checked, 0);

			if (arg->agg->size > 0)
				memcpy(region->bytes + offset, source, (size_t)arg->agg->size);

			offset += zc_align_up(arg->agg->size, 16);
		}
	}

	/* Remembers where the cells are for va_start. */
	frame->vararg_base = region->base;
	frame->vararg_size = total;

	/* Succeeded: the arguments are laid out. */
	return 0;
}

/*
 * Runs one block from the frame's current instruction up to its terminator,
 * or up to a call that made a new frame.
 *
 * Counts each instruction against the step limit.  A terminator sets
 * *next_block, or *returned for a return.  After a call into an IR function
 * the frame's position is the instruction after the call and the new frame is
 * innermost.  Returns 0, or 1 when the run stopped.
 */
static int
interp_block(
	struct interp *interp,
	struct interp_frame *frame,
	uint32_t *next_block,
	int *returned)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	struct ir_interp_result *result;
	uint32_t count;
	uint32_t index;
	int terminator;
	int stopped;

	block = ir_block_at(frame->func, frame->block_index);
	count = ir_inst_count(block);
	result = interp->result;

	/* Runs the block's instructions in order, from where the frame stopped last. */
	for (index = frame->inst_index;
	     index < count;
	     index++) {
		inst = ir_inst_at(block, index);

		/* Counts the step and stops at the limit. */
		frame->inst_index = index;
		interp->current_inst = inst;
		result->steps++;
		if (result->steps > interp->step_limit)
			return run_limit(interp, "step limit exceeded");

		stopped = interp_inst(interp, frame, inst, next_block, returned);
		if (stopped != 0)
			return 1;

		/* A call into an IR function: the callee runs first, and this frame resumes after the call. */
		if (interp->frame != frame) {
			/* A fork runs its call instruction once more for the next thread. */
			frame->inst_index = index + 1;
			if (frame->omp_repeat) {
				frame->inst_index = index;
				frame->omp_repeat = 0;
			}

			return 0;
		}

		/* A terminator ends the block. */
		terminator = ir_op_is_terminator(inst->op);
		if (terminator)
			return 0;
	}

	/* A verified block ends in a terminator, so this cannot happen. */
	return trap(interp, NULL, "block ends without a terminator");
}

/*
 * Runs one instruction.
 *
 * Returns 0, or 1 when the run stopped.
 */
static int
interp_inst(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst,
	uint32_t *next_block,
	int *returned)
{
	int stopped;

	/* Sends the instruction to the function that runs its kind. */
	switch (inst->op) {
	case IR_COPY:
	case IR_CONST:
	case IR_SLOTADDR:
	case IR_GLOBALADDR:
		stopped = exec_value(interp, frame, inst);
		break;

	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_MULHU:
	case IR_MULHS:
	case IR_ROTL:
		stopped = exec_int_binary(interp, frame, inst);
		break;

	case IR_NEG:
	case IR_NOT:
		stopped = exec_int_unary(interp, frame, inst);
		break;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
		stopped = exec_float_binary(interp, frame, inst);
		break;

	case IR_ICMP:
	case IR_FCMP:
		stopped = exec_compare(interp, frame, inst);
		break;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		stopped = exec_convert(interp, frame, inst);
		break;

	case IR_LOAD:
		stopped = exec_load(interp, frame, inst);
		break;

	case IR_STORE:
		stopped = exec_store(interp, frame, inst);
		break;

	case IR_MEMCPY:
	case IR_MEMSET:
	case IR_ALLOCA:
		stopped = exec_memory_block(interp, frame, inst);
		break;

	case IR_STACKSAVE:
	case IR_STACKRESTORE:
		stopped = exec_stack(interp, frame, inst);
		break;

	case IR_FRAMEADDR:
		/* The frame has no machine address here; the stack top at entry stands for it. */
		frame_set_int(frame, inst->result, interp->pointer_type, frame->stack_mark);
		stopped = 0;
		break;

	case IR_RETADDR:
		/* The call has no machine address here; the caller's stack top at its call stands for it. */
		frame_set_int(frame, inst->result, interp->pointer_type,
			frame->caller != NULL ? frame->caller->stack_mark : frame->stack_mark);
		stopped = 0;
		break;

	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_STORE:
	case IR_ATOMIC_RMW:
	case IR_CMPXCHG:
	case IR_FENCE:
		stopped = exec_atomic(interp, frame, inst);
		break;

	case IR_CALL:
		stopped = exec_call(interp, frame, inst);
		break;

	case IR_VASTART:
	case IR_VAARG:
	case IR_VACOPY:
	case IR_VAEND:
		stopped = exec_va(interp, frame, inst);
		break;

	case IR_ASM:
		/* The interpreter has no machine instructions: an empty text only orders the statements around it. */
		stopped = 0;
		if (inst->inline_asm == NULL || inst->inline_asm->text[0] != '\0' || inst->inline_asm->operand_count != 0)
			stopped = trap(interp, inst, "asm cannot be interpreted");

		break;

	case IR_BR:
	case IR_CBR:
	case IR_SWITCH:
	case IR_RET:
	case IR_UNREACHABLE:
		stopped = exec_terminator(interp, frame, inst, next_block, returned);
		break;

	default:
		stopped = trap(interp, inst, "unknown operation");
		break;
	}

	/* Reports whether the run stopped. */
	return stopped;
}

/*
 * Runs a copy, a constant, or the address of a slot or a symbol.
 */
static int
exec_value(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	struct zc_fp fvalue;
	unsigned char object[16];
	uint64_t value;
	enum zc_fp_format format;
	int is_floating;

	/* Floating copies and constants go to the floating registers. */
	is_floating = ir_type_is_float(inst->type);

	/* Computes the result by operation. */
	switch (inst->op) {
	case IR_COPY:
		/* A floating copy moves the register's value; an integer copy moves its bits. */
		if (is_floating) {
			operand_fvalue(frame, &inst->a[0], &fvalue);
			frame_set_float(frame, inst->result, &fvalue);
		} else {
			value = get_int(interp, frame, &inst->a[0], inst->type);
			frame_set_int(frame, inst->result, inst->type, value);
		}

		break;

	case IR_CONST:
		if (is_floating) {
			/* The floating constant is object bytes: the low then the high 8 bytes, little endian. */
			memset(object, 0, sizeof(object));
			zc_put_le(object, inst->imm_low, 8);
			zc_put_le(object + 8, inst->imm_high, 8);
			format = type_format(inst->type);
			zc_fp_decode(object, format, &fvalue);
			frame_set_float(frame, inst->result, &fvalue);
		} else {
			frame_set_int(frame, inst->result, inst->type, inst->imm_low);
		}

		break;

	case IR_SLOTADDR:
		if (inst->slot >= frame->func->slots.count)
			return trap(interp, inst, "slot out of range");

		frame_set_int(frame, inst->result, interp->pointer_type, frame->slot_bases[inst->slot]);
		break;

	default:
		/* IR_GLOBALADDR: the symbol's address plus the offset. */
		value = get_int(interp, frame, &inst->a[0], interp->pointer_type);
		frame_set_int(frame, inst->result, interp->pointer_type, value);
		break;
	}

	/* Succeeded: the result register is set. */
	return 0;
}

/*
 * Runs an integer binary operation with its traps.
 *
 * Addition, subtraction and multiplication wrap.  A zero divisor, a signed
 * minimum divided by -1 and a shift count of the width or more trap.
 */
static int
exec_int_binary(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	enum zc_int_op operation;
	enum zc_int_status status;
	uint64_t left;
	uint64_t right;
	uint64_t minimum;
	uint64_t value;
	uint64_t mask;
	unsigned width;
	unsigned shift;
	int is_signed;
	int divides;

	/* Computes the upper 64 bits of a 64x64->128 product. */
	if (inst->op == IR_MULHU || inst->op == IR_MULHS) {
		left = get_int(interp, frame, &inst->a[0], IR_I64);
		right = get_int(interp, frame, &inst->a[1], IR_I64);
		is_signed = 0;
		if (inst->op == IR_MULHS)
			is_signed = 1;

		value = ir_mulh64(left, right, is_signed);
		frame_set_int(frame, inst->result, IR_I64, value);
		return 0;
	}

	/* Rotates a 32-bit or 64-bit integer left by (right mod width) bits. */
	if (inst->op == IR_ROTL) {
		width = ir_type_size(inst->type) * 8U;
		left = get_int(interp, frame, &inst->a[0], inst->type);
		right = get_int(interp, frame, &inst->a[1], inst->type);
		shift = (unsigned)(right & (uint64_t)(width - 1U));
		mask = (width == 64U) ? ~(uint64_t)0 : (((uint64_t)1 << width) - 1U);
		left &= mask;
		if (shift == 0U)
			value = left;
		else
			value = ((left << shift) | (left >> (width - shift))) & mask;

		frame_set_int(frame, inst->result, inst->type, value);
		return 0;
	}

	/* Chooses the arithmetic operation and whether the operands are read as signed. */
	is_signed = 0;
	divides = 0;
	switch (inst->op) {
	case IR_ADD:
		operation = ZC_INT_ADD;
		break;

	case IR_SUB:
		operation = ZC_INT_SUB;
		break;

	case IR_MUL:
		operation = ZC_INT_MUL;
		break;

	case IR_SDIV:
		operation = ZC_INT_DIV;
		is_signed = 1;
		divides = 1;
		break;

	case IR_UDIV:
		operation = ZC_INT_DIV;
		divides = 1;
		break;

	case IR_SREM:
		operation = ZC_INT_REM;
		is_signed = 1;
		divides = 1;
		break;

	case IR_UREM:
		operation = ZC_INT_REM;
		divides = 1;
		break;

	case IR_AND:
		operation = ZC_INT_AND;
		break;

	case IR_OR:
		operation = ZC_INT_OR;
		break;

	case IR_XOR:
		operation = ZC_INT_XOR;
		break;

	case IR_SHL:
		operation = ZC_INT_SHL;
		break;

	case IR_LSHR:
		operation = ZC_INT_SHR;
		break;

	default:
		/* IR_ASHR: the shift fills with the sign bit. */
		operation = ZC_INT_SHR;
		is_signed = 1;
		break;
	}

	/* Reads the operands cut to the type's width, sign-extended for a signed operation. */
	width = type_width(inst->type);
	left = get_int(interp, frame, &inst->a[0], inst->type);
	right = get_int(interp, frame, &inst->a[1], inst->type);
	left = zc_int_wrap(left, width, is_signed);
	right = zc_int_wrap(right, width, is_signed);

	/* A zero divisor, and the signed minimum divided by -1, are undefined. */
	if (divides && right == 0)
		return trap(interp, inst, "division by zero");

	minimum = zc_int_wrap((uint64_t)1 << (width - 1), width, 1);
	if (divides && is_signed && left == minimum && right == (uint64_t)-1)
		return trap(interp, inst, "division overflow");

	/* Computes; a signed result outside the width cannot arise from the unsigned operations. */
	status = zc_int_binary(operation, left, right, width, is_signed, &value);
	if (status == ZC_INT_DIVIDE_BY_ZERO)
		return trap(interp, inst, "division by zero");

	if (status == ZC_INT_BAD_SHIFT)
		return trap(interp, inst, "shift count out of range");

	if (status == ZC_INT_OVERFLOW && divides)
		return trap(interp, inst, "division overflow");

	/* Stores the wrapped result. */
	frame_set_int(frame, inst->result, inst->type, value);

	/* Succeeded: the result register is set. */
	return 0;
}

/*
 * Runs a negation or a bitwise complement.
 */
static int
exec_int_unary(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	uint64_t value;

	/* Reads the operand cut to the type's width. */
	value = get_int(interp, frame, &inst->a[0], inst->type);

	/* Negation is 0 - value; the complement flips every bit; both wrap at the width. */
	if (inst->op == IR_NEG)
		value = (uint64_t)0 - value;
	else
		value = ~value;

	frame_set_int(frame, inst->result, inst->type, value);

	/* Succeeded: the result register is set. */
	return 0;
}

/*
 * Runs a floating binary operation (or a negation) in software.
 *
 * The result is rounded to the type's format by the operation; a division by
 * zero gives an infinity and an invalid operation a NaN, as IEEE 754's
 * default handling does.
 */
static int
exec_float_binary(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	struct zc_fp left;
	struct zc_fp right;
	struct zc_fp value;
	enum zc_fp_format format;

	ZC_UNUSED_PARAMETER(interp);

	/* Reads the operand and works in the type's format. */
	format = type_format(inst->type);
	operand_fvalue(frame, &inst->a[0], &left);

	/* Negation flips the sign bit, NaN and zero included. */
	if (inst->op == IR_FNEG) {
		value = left;
		value.negative = !value.negative;
		frame_set_float(frame, inst->result, &value);
		return 0;
	}

	/* The four operations round the exact result to the format. */
	operand_fvalue(frame, &inst->a[1], &right);
	switch (inst->op) {
	case IR_FADD:
		zc_fp_add(&left, &right, format, &value);
		break;

	case IR_FSUB:
		zc_fp_sub(&left, &right, format, &value);
		break;

	case IR_FMUL:
		zc_fp_mul(&left, &right, format, &value);
		break;

	default:
		/* IR_FDIV. */
		zc_fp_div(&left, &right, format, &value);
		break;
	}

	frame_set_float(frame, inst->result, &value);

	/* Succeeded: the result register is set. */
	return 0;
}

/*
 * Runs an integer or floating comparison; the result is an I32 0 or 1.
 */
static int
exec_compare(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	struct zc_fp fleft;
	struct zc_fp fright;
	uint64_t left;
	uint64_t right;
	unsigned width;
	int is_signed;
	int order;
	int truth;

	truth = 0;

	/* A floating comparison orders the two values; 2 means unordered (a NaN). */
	if (inst->op == IR_FCMP) {
		operand_fvalue(frame, &inst->a[0], &fleft);
		operand_fvalue(frame, &inst->a[1], &fright);
		order = zc_fp_compare(&fleft, &fright);

		/* Only "not equal" holds when a NaN is involved. */
		switch (inst->cond) {
		case IR_FEQ:
			truth = (order == 0);
			break;

		case IR_FNE:
			truth = (order != 0);
			break;

		case IR_FLT:
			truth = (order == -1);
			break;

		case IR_FLE:
			truth = (order == -1 || order == 0);
			break;

		case IR_FGT:
			truth = (order == 1);
			break;

		case IR_FGE:
			truth = (order == 1 || order == 0);
			break;

		default:
			return trap(interp, inst, "bad floating condition");
		}

		frame_set_int(frame, inst->result, IR_I32, (uint64_t)truth);
		return 0;
	}

	/* An integer comparison reads the operands as signed or unsigned by its condition. */
	is_signed = 0;
	switch (inst->cond) {
	case IR_SLT:
	case IR_SLE:
	case IR_SGT:
	case IR_SGE:
		is_signed = 1;
		break;

	default:
		break;
	}

	width = type_width(inst->type);
	left = get_int(interp, frame, &inst->a[0], inst->type);
	right = get_int(interp, frame, &inst->a[1], inst->type);
	left = zc_int_wrap(left, width, is_signed);
	right = zc_int_wrap(right, width, is_signed);
	order = zc_int_compare(left, right, is_signed);

	/* Turns the order into the condition's truth. */
	switch (inst->cond) {
	case IR_EQ:
		truth = (order == 0);
		break;

	case IR_NE:
		truth = (order != 0);
		break;

	case IR_SLT:
	case IR_ULT:
		truth = (order < 0);
		break;

	case IR_SLE:
	case IR_ULE:
		truth = (order <= 0);
		break;

	case IR_SGT:
	case IR_UGT:
		truth = (order > 0);
		break;

	case IR_SGE:
	case IR_UGE:
		truth = (order >= 0);
		break;

	default:
		return trap(interp, inst, "bad integer condition");
	}

	frame_set_int(frame, inst->result, IR_I32, (uint64_t)truth);

	/* Succeeded: the result register is set. */
	return 0;
}

/*
 * Runs a conversion between integer widths, between integers and floating
 * values, or between floating formats.
 */
static int
exec_convert(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	struct zc_fp fvalue;
	struct zc_fp converted;
	uint64_t value;
	unsigned status;
	int is_signed;

	/* Converts by operation. */
	switch (inst->op) {
	case IR_SEXT:
		/* Sign extension reads the source as signed at its own width. */
		value = get_int(interp, frame, &inst->a[0], inst->from_type);
		value = zc_int_wrap(value, type_width(inst->from_type), 1);
		frame_set_int(frame, inst->result, inst->type, value);
		break;

	case IR_ZEXT:
	case IR_TRUNC:
		/* Zero extension and truncation both keep the low bits of the source. */
		value = get_int(interp, frame, &inst->a[0], inst->from_type);
		value = zc_int_wrap(value, type_width(inst->from_type), 0);
		frame_set_int(frame, inst->result, inst->type, value);
		break;

	case IR_SITOFP:
	case IR_UITOFP:
		/* An integer converts to the nearest value of the floating format. */
		is_signed = (inst->op == IR_SITOFP);
		value = get_int(interp, frame, &inst->a[0], inst->from_type);
		value = zc_int_wrap(value, type_width(inst->from_type), is_signed);
		zc_fp_from_int(value, is_signed, type_format(inst->type), &converted);
		frame_set_float(frame, inst->result, &converted);
		break;

	case IR_FPTOSI:
	case IR_FPTOUI:
		/* A floating value truncates toward zero; a NaN or an out-of-range value is undefined. */
		is_signed = (inst->op == IR_FPTOSI);
		operand_fvalue(frame, &inst->a[0], &fvalue);
		status = zc_fp_to_int(&fvalue, type_width(inst->type), is_signed, &value);
		if ((status & ZC_FP_INVALID) != 0)
			return trap(interp, inst, "float to integer out of range");

		frame_set_int(frame, inst->result, inst->type, value);
		break;

	default:
		/* IR_FPEXT and IR_FPTRUNC: the value is converted to the result's format. */
		operand_fvalue(frame, &inst->a[0], &converted);
		zc_fp_convert(&converted, type_format(inst->from_type), type_format(inst->type));
		frame_set_float(frame, inst->result, &converted);
		break;
	}

	/* Succeeded: the result register is set. */
	return 0;
}

/*
 * Runs a checked load.
 */
static int
exec_load(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	struct zc_fp fvalue;
	unsigned char *bytes;
	unsigned char object[16];
	uint64_t address;
	uint64_t value;
	unsigned size;
	int checked;
	int is_floating;

	/* The address is the base operand plus the instruction's offset. */
	address = get_int(interp, frame, &inst->a[0], interp->pointer_type);
	address = zc_int_wrap(address + (uint64_t)inst->offset, interp->pointer_size * 8, 0);
	size = ir_type_size(inst->type);
	is_floating = ir_type_is_float(inst->type);

	/* The whole object must lie inside one live region. */
	checked = region_access(interp, address, size, 0, &bytes);
	if (checked != ACCESS_OK)
		return trap_access(interp, inst, checked, 0);

	/* A floating object is decoded from its bytes (its object bytes are reversed in a big-endian target); an integer is read in the target's byte order. */
	if (is_floating) {
		memset(object, 0, sizeof(object));
		memcpy(object, bytes, size);
		if (interp->big_endian)
			zc_bytes_reverse(object, size);

		zc_fp_decode(object, type_format(inst->type), &fvalue);
		frame_set_float(frame, inst->result, &fvalue);
	} else {
		value = zc_get_endian(bytes, size, interp->big_endian);
		frame_set_int(frame, inst->result, inst->type, value);
	}

	/* Succeeded: the result register is set. */
	return 0;
}

/*
 * Runs a checked store.
 */
static int
exec_store(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	struct zc_fp fvalue;
	unsigned char *bytes;
	unsigned char object[16];
	uint64_t address;
	uint64_t value;
	unsigned size;
	int checked;
	int is_floating;

	/* The address is the base operand plus the instruction's offset. */
	address = get_int(interp, frame, &inst->a[0], interp->pointer_type);
	address = zc_int_wrap(address + (uint64_t)inst->offset, interp->pointer_size * 8, 0);
	size = ir_type_size(inst->type);
	is_floating = ir_type_is_float(inst->type);

	/* The whole object must lie inside one live, writable region. */
	checked = region_access(interp, address, size, 1, &bytes);
	if (checked != ACCESS_OK)
		return trap_access(interp, inst, checked, 1);

	/* A floating value is written as its object bytes (reversed in a big-endian target); an integer in the target's byte order. */
	if (is_floating) {
		operand_fvalue(frame, &inst->a[1], &fvalue);
		memset(object, 0, sizeof(object));
		zc_fp_encode(&fvalue, type_format(inst->type), object);
		if (interp->big_endian)
			zc_bytes_reverse(object, size);

		memcpy(bytes, object, size);
	} else {
		value = get_int(interp, frame, &inst->a[1], inst->type);
		zc_put_endian(bytes, value, size, interp->big_endian);
	}

	/* Succeeded: the memory holds the value. */
	return 0;
}

/*
 * Copies size bytes between two checked ranges; a plain copy traps if they overlap.
 */
static int
copy_bytes(
	struct interp *interp,
	const struct ir_inst *inst,
	uint64_t destination,
	uint64_t source,
	uint64_t size)
{
	unsigned char *to;
	unsigned char *from;
	int checked;

	/* An empty copy touches nothing. */
	if (size == 0)
		return 0;

	/* Both ranges must lie inside live regions, the destination writable. */
	checked = region_access(interp, source, size, 0, &from);
	if (checked != ACCESS_OK)
		return trap_access(interp, inst, checked, 0);

	checked = region_access(interp, destination, size, 1, &to);
	if (checked != ACCESS_OK)
		return trap_access(interp, inst, checked, 1);

	/* A copy between overlapping ranges is undefined. */
	if (destination < source + size && source < destination + size)
		return trap(interp, inst, "overlapping memcpy");

	memcpy(to, from, (size_t)size);

	/* Succeeded: the bytes are copied. */
	return 0;
}

/*
 * Runs a block copy, a block fill or a stack allocation.
 */
static int
exec_memory_block(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	unsigned char *bytes;
	uint64_t destination;
	uint64_t source;
	uint64_t size;
	uint64_t fill;
	uint64_t base;
	int checked;
	int stopped;

	/* Runs by operation. */
	switch (inst->op) {
	case IR_MEMCPY:
		destination = get_int(interp, frame, &inst->a[0], interp->pointer_type);
		source = get_int(interp, frame, &inst->a[1], interp->pointer_type);
		stopped = copy_bytes(interp, inst, destination, source, inst->size);
		return stopped;

	case IR_MEMSET:
		destination = get_int(interp, frame, &inst->a[0], interp->pointer_type);
		fill = get_int(interp, frame, &inst->a[1], IR_I32) & 0xff;
		checked = region_access(interp, destination, inst->size, 1, &bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, inst, checked, 1);

		if (inst->size > 0)
			memset(bytes, (int)fill, (size_t)inst->size);

		return 0;

	default:
		break;
	}

	/* IR_ALLOCA: a block on the stack that lives until the function returns. */
	size = get_int(interp, frame, &inst->a[0], interp->pointer_type);
	stopped = stack_alloc(interp, size, inst->align, &base);
	if (stopped != 0)
		return 1;

	frame_set_int(frame, inst->result, interp->pointer_type, base);

	/* Succeeded: the block's address is in the result register. */
	return 0;
}

/*
 * Runs a branch, a switch, a return or an unreachable marker.
 */
static int
exec_terminator(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst,
	uint32_t *next_block,
	int *returned)
{
	const struct ir_switch *table;
	uint64_t value;
	unsigned width;
	unsigned low;
	unsigned high;
	unsigned middle;
	int returns_integer;
	int returns_floating;

	/* Runs by operation. */
	switch (inst->op) {
	case IR_BR:
		*next_block = inst->a[0].u.block;
		return 0;

	case IR_CBR:
		/* A nonzero condition goes to the first block, zero to the second. */
		value = get_int(interp, frame, &inst->a[0], IR_I32);
		if (value != 0)
			*next_block = inst->a[1].u.block;
		else
			*next_block = inst->a[2].u.block;

		return 0;

	case IR_SWITCH:
		/* The case values are the low bits of the type's width, sorted, so a binary search finds the case. */
		table = inst->switch_table;
		width = type_width(inst->type);
		value = get_int(interp, frame, &inst->a[0], inst->type);
		value = zc_int_wrap(value, width, 0);
		*next_block = table->default_block;
		low = 0;
		high = table->case_count;
		while (low < high) {
			middle = low + (high - low) / 2;
			if (table->cases[middle].value == value) {
				*next_block = table->cases[middle].block;
				break;
			}

			if (table->cases[middle].value < value)
				low = middle + 1;
			else
				high = middle;
		}

		return 0;

	case IR_RET:
		/* A scalar result goes in the frame; an aggregate result is the address of the object. */
		returns_integer = ir_type_is_int(frame->func->ret_type);
		returns_floating = ir_type_is_float(frame->func->ret_type);
		if (returns_integer)
			frame->return_value = get_int(interp, frame, &inst->a[0], frame->func->ret_type);
		else if (returns_floating)
			operand_fvalue(frame, &inst->a[0], &frame->return_fvalue);
		else if (frame->func->ret_type == IR_BLK)
			frame->return_value = get_int(interp, frame, &inst->a[0], interp->pointer_type);

		*returned = 1;
		return 0;

	default:
		break;
	}

	/* IR_UNREACHABLE: reaching it is undefined; a trap marker stops by definition. */
	if ((inst->flags & IR_FLAG_TRAP) != 0)
		return trap(interp, inst, "trap executed");

	return trap(interp, inst, "unreachable executed");
}

/*
 * Runs a call to an IR function or a built-in.
 */
static int
exec_call(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	const struct ir_call *call;
	const struct ir_call_arg *arg;
	const struct ir_symbol *symbol;
	const struct helper_entry *helper;
	const struct atomic_helper_entry *atomic;
	const struct omp_entry *omp;
	struct interp_region *region;
	struct zc_fp *fargs;
	struct zc_fp fvalue;
	uint64_t *args;
	uint64_t address;
	uint64_t value;
	unsigned count;
	unsigned index;
	int status;
	int difference;
	int is_floating;
	int returns_integer;

	call = inst->call;
	count = call->arg_count;

	/* Finds the function the callee address names; anything else is not callable. */
	address = get_int(interp, frame, &call->callee, interp->pointer_type);
	region = region_find(interp, address);
	if (region == NULL || region->kind != REGION_FUNCTION || region->base != address)
		return trap(interp, inst, "call through non-function pointer");

	symbol = ir_symbol_at(interp->module, region->owner);

	/* Evaluates the arguments in the caller's frame. */
	args = zc_xcalloc((size_t)count + 1, sizeof(uint64_t));
	fargs = zc_xcalloc((size_t)count + 1, sizeof(struct zc_fp));
	for (index = 0;
	     index < count;
	     index++) {
		arg = &call->args[index];
		is_floating = ir_type_is_float(arg->type);
		if (is_floating)
			operand_fvalue(frame, &arg->value, &fargs[index]);
		else if (arg->type == IR_BLK)
			args[index] = get_int(interp, frame, &arg->value, interp->pointer_type);
		else
			args[index] = get_int(interp, frame, &arg->value, arg->type);
	}

	/* The OpenMP runtime's fork is run by the interpreter itself, one thread after another. */
	if (symbol->func == NULL) {
		difference = strcmp(symbol->name, INTERP_FORK_NAME);
		if (difference == 0) {
			status = exec_omp_fork(interp, frame, args, count);
			free(args);
			free(fargs);
			return status;
		}
	}

	/* Runs the callee: an IR function, or for an external one a runtime helper or a built-in. */
	value = 0;
	memset(&fvalue, 0, sizeof(fvalue));
	helper = NULL;
	atomic = NULL;
	omp = NULL;
	if (symbol->func == NULL) {
		helper = helper_find(symbol->name);
		if (helper == NULL)
			atomic = atomic_helper_find(symbol->name);

		if (helper == NULL && atomic == NULL)
			omp = omp_find(symbol->name);
	}

	if (symbol->func != NULL) {
		status = interp_call(interp, symbol->func, args, fargs, call, frame, NULL, NULL);
	} else if (helper != NULL) {
		status = exec_helper(interp, inst, helper, args, fargs, &value, &fvalue);
	} else if (atomic != NULL) {
		status = exec_atomic_helper(interp, inst, atomic, args, &value);
	} else if (omp != NULL) {
		/* An OpenMP built-in is called with the types its signature names, or the run traps. */
		if (omp_signature_ok(interp, omp, call))
			status = exec_omp_builtin(interp, omp, args, &value, &fvalue);
		else
			status = trap_builtin_types(interp, symbol->name);
	} else {
		status = exec_builtin(interp, symbol->name, args, count, &value);
	}

	free(args);
	free(fargs);

	/* An external function that is not a built-in cannot be run. */
	if (symbol->func == NULL && status == BUILTIN_UNKNOWN)
		return trap_named(interp, inst, "undefined function", symbol->name);

	/* A stopped run ends here. */
	if (status != 0)
		return 1;

	/* An IR function's result reaches the register when that function returns. */
	if (symbol->func != NULL)
		return 0;

	/* A helper or OpenMP built-in with a floating result stores it in the call's register now. */
	if ((helper != NULL || omp != NULL) && ir_type_is_float(call->ret_type)) {
		frame_set_float(frame, inst->result, &fvalue);
		return 0;
	}

	/* A built-in's result is an integer, stored in the call's register now. */
	returns_integer = ir_type_is_int(call->ret_type);
	if (returns_integer)
		frame_set_int(frame, inst->result, call->ret_type, value);

	/* Succeeded: the call is done. */
	return 0;
}

/*
 * Runs va_start, va_arg, va_copy or va_end.
 *
 * A va_list object holds, in its first pointer-size bytes (in the target's
 * byte order), the address of a 24-byte
 * cursor region: the base of the "..." cells, the offset of the next cell and
 * the total size of the cells.  va_arg reads a cell and moves the offset on.
 */
static int
exec_va(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	struct interp_region *region;
	struct interp_region *copy;
	struct zc_fp fvalue;
	unsigned char *list_bytes;
	unsigned char *cursor;
	unsigned char *cell;
	unsigned char *destination_bytes;
	unsigned char object[16];
	uint64_t list_address;
	uint64_t source_list;
	uint64_t cursor_address;
	uint64_t base;
	uint64_t offset;
	uint64_t total;
	uint64_t step;
	uint64_t destination;
	uint64_t value;
	unsigned size;
	int checked;
	int stopped;
	int is_floating;

	/* va_end releases nothing: the cursor goes away with the call. */
	if (inst->op == IR_VAEND)
		return 0;

	/* The first operand is the address of the va_list object the instruction names. */
	list_address = get_int(interp, frame, &inst->a[0], interp->pointer_type);

	/* va_start makes a fresh cursor over this call's "..." cells and stores its address. */
	if (inst->op == IR_VASTART) {
		stopped = aux_alloc(interp, CURSOR_SIZE, &region);
		if (stopped != 0)
			return 1;

		zc_put_le(region->bytes, frame->vararg_base, 8);
		zc_put_le(region->bytes + 8, 0, 8);
		zc_put_le(region->bytes + 16, frame->vararg_size, 8);
		checked = region_access(interp, list_address, interp->pointer_size, 1, &list_bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, inst, checked, 1);

		zc_put_endian(list_bytes, region->base, interp->pointer_size, interp->big_endian);
		return 0;
	}

	/* va_copy reads the source list's cursor and makes an equal one for the destination. */
	if (inst->op == IR_VACOPY) {
		source_list = get_int(interp, frame, &inst->a[1], interp->pointer_type);
		checked = region_access(interp, source_list, interp->pointer_size, 0, &list_bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, inst, checked, 0);

		cursor_address = zc_get_endian(list_bytes, interp->pointer_size, interp->big_endian);
		checked = region_access(interp, cursor_address, CURSOR_SIZE, 0, &cursor);
		if (checked != ACCESS_OK)
			return trap_access(interp, inst, checked, 0);

		/* The source cursor's bytes stay valid when another region is made: each region owns its bytes. */
		stopped = aux_alloc(interp, CURSOR_SIZE, &copy);
		if (stopped != 0)
			return 1;

		memcpy(copy->bytes, cursor, (size_t)CURSOR_SIZE);
		checked = region_access(interp, list_address, interp->pointer_size, 1, &list_bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, inst, checked, 1);

		zc_put_endian(list_bytes, copy->base, interp->pointer_size, interp->big_endian);
		return 0;
	}

	/* va_arg: finds the cursor the list points at. */
	checked = region_access(interp, list_address, interp->pointer_size, 0, &list_bytes);
	if (checked != ACCESS_OK)
		return trap_access(interp, inst, checked, 0);

	cursor_address = zc_get_endian(list_bytes, interp->pointer_size, interp->big_endian);
	region = region_find(interp, cursor_address);
	if (region == NULL || region->kind != REGION_VARARG || region->base != cursor_address || region->size != CURSOR_SIZE)
		return trap(interp, inst, "invalid va_list");

	cursor = region->bytes;
	base = zc_get_le(cursor, 8);
	offset = zc_get_le(cursor + 8, 8);
	total = zc_get_le(cursor + 16, 8);

	/* A scalar takes one 16-byte cell; an aggregate its size rounded up to 16. */
	step = 16;
	if (inst->type == IR_BLK)
		step = zc_align_up(inst->agg->size, 16);

	if (offset + step > total)
		return trap(interp, inst, "va_arg past the end");

	/* Reads the cell and moves the cursor past it. */
	is_floating = ir_type_is_float(inst->type);
	checked = region_access(interp, base + offset, step, 0, &cell);
	if (checked != ACCESS_OK)
		return trap_access(interp, inst, checked, 0);

	if (inst->type == IR_BLK) {
		destination = get_int(interp, frame, &inst->a[1], interp->pointer_type);
		checked = region_access(interp, destination, inst->agg->size, 1, &destination_bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, inst, checked, 1);

		if (inst->agg->size > 0)
			memmove(destination_bytes, cell, (size_t)inst->agg->size);
	} else if (is_floating) {
		memcpy(object, cell, 16);
		zc_fp_decode(object, type_format(inst->type), &fvalue);
		frame_set_float(frame, inst->result, &fvalue);
	} else {
		size = ir_type_size(inst->type);
		value = zc_get_le(cell, size);
		frame_set_int(frame, inst->result, inst->type, value);
	}

	zc_put_le(cursor + 8, offset + step, 8);

	/* Succeeded: the argument is read. */
	return 0;
}

/*
 * IR_STACKSAVE, IR_STACKRESTORE.
 *
 * A save takes the stack top; a restore gives back every block taken after
 * it, so a later access to one of them is out of bounds.
 *
 * Procedure referenced: [C99] 6.2.4p5 (the lifetime of a variable length
 * array ends when its block does) and 6.7.5.2p4.
 */
static int
exec_stack(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	uint64_t position;

	/* A save names the place the next block would take. */
	if (inst->op == IR_STACKSAVE) {
		frame_set_int(frame, inst->result, interp->pointer_type, interp->stack_top);
		return 0;
	}

	/* A restore goes back to a place of this call that is not past the top. */
	position = get_int(interp, frame, &inst->a[0], interp->pointer_type);
	if (position < frame->stack_mark || position > interp->stack_top)
		return trap(interp, inst, "stackrestore out of range");

	/* The blocks taken since then are gone and their addresses are free again. */
	regions_remove_from(interp, position, ADDRESS_ARGV);
	interp->stack_top = position;

	/* Succeeded: the stack is back at the saved place. */
	return 0;
}

/*
 * Returns the value an atomic read-modify-write leaves in the object, given
 * the old value and the operand.
 *
 * Returns 0, or 1 when op is not one of the six operations.  The caller cuts
 * the result to the type's width.
 *
 * Procedure referenced: [C17] 7.17.7.5 (the fetch operations compute the old
 * value op the operand) and 7.17.7.2 (exchange stores the operand).
 */
static int
atomic_rmw_value(
	enum ir_rmw_op op,
	uint64_t old,
	uint64_t operand,
	uint64_t *result)
{
	/* Computes by operation. */
	switch (op) {
	case IR_RMW_XCHG:
		*result = operand;
		break;

	case IR_RMW_ADD:
		*result = old + operand;
		break;

	case IR_RMW_SUB:
		*result = old - operand;
		break;

	case IR_RMW_AND:
		*result = old & operand;
		break;

	case IR_RMW_OR:
		*result = old | operand;
		break;

	case IR_RMW_XOR:
		*result = old ^ operand;
		break;

	default:
		return 1;
	}

	/* Succeeded: the new value. */
	return 0;
}

/*
 * The five atomic operations.
 *
 * The run has one thread, so each is an ordinary access: the order is
 * ignored and a fence does nothing.  The address goes through the same
 * region check as a load and a store.
 *
 * Procedure referenced: [C17] 7.17.7.1 to 7.17.7.5 (load, store, exchange,
 * compare-exchange, fetch) and 7.17.4 (fences).
 */
static int
exec_atomic(
	struct interp *interp,
	struct interp_frame *frame,
	const struct ir_inst *inst)
{
	unsigned char *bytes;
	unsigned char *expected_bytes;
	uint64_t address;
	uint64_t expected_address;
	uint64_t old;
	uint64_t operand;
	uint64_t updated;
	unsigned size;
	int is_write;
	int checked;

	/* A fence orders nothing in a run of one thread. */
	if (inst->op == IR_FENCE)
		return 0;

	/* The operations are on integers only. */
	if (ir_type_is_int(inst->type) == 0)
		return trap(interp, inst, "atomic operation on a non-integer type");

	size = ir_type_size(inst->type);
	address = get_int(interp, frame, &inst->a[0], interp->pointer_type);

	/* A load reads the object; every other operation may write it. */
	is_write = inst->op != IR_ATOMIC_LOAD;
	checked = region_access(interp, address, size, is_write, &bytes);
	if (checked != ACCESS_OK)
		return trap_access(interp, inst, checked, is_write);

	old = zc_get_endian(bytes, size, interp->big_endian);

	/* Runs by operation; a write keeps the low size bytes of the value, which is the wrap to the type's width. */
	switch (inst->op) {
	case IR_ATOMIC_LOAD:
		frame_set_int(frame, inst->result, inst->type, old);
		break;

	case IR_ATOMIC_STORE:
		operand = get_int(interp, frame, &inst->a[1], inst->type);
		zc_put_endian(bytes, operand, size, interp->big_endian);
		break;

	case IR_ATOMIC_RMW:
		operand = get_int(interp, frame, &inst->a[1], inst->type);
		if (atomic_rmw_value(inst->rmw_op, old, operand, &updated) != 0)
			return trap(interp, inst, "unknown atomic operation");

		zc_put_endian(bytes, updated, size, interp->big_endian);
		frame_set_int(frame, inst->result, inst->type, old);
		break;

	default:
		/* A compare-exchange reads the expected value through its pointer too, and writes it back on a mismatch. */
		expected_address = get_int(interp, frame, &inst->a[1], interp->pointer_type);
		checked = region_access(interp, expected_address, size, 1, &expected_bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, inst, checked, 1);

		operand = get_int(interp, frame, &inst->a[2], inst->type);
		if (old == zc_get_endian(expected_bytes, size, interp->big_endian)) {
			zc_put_endian(bytes, operand, size, interp->big_endian);
			frame_set_int(frame, inst->result, IR_I32, 1);
		} else {
			zc_put_endian(expected_bytes, old, size, interp->big_endian);
			frame_set_int(frame, inst->result, IR_I32, 0);
		}

		break;
	}

	/* Succeeded: the operation is done. */
	return 0;
}

/*
 * Returns argument index of a built-in call, or 0 when the call gave fewer.
 */
static uint64_t
builtin_arg(
	const uint64_t *args,
	unsigned count,
	unsigned index)
{
	/* A call with too few arguments reads the missing ones as 0. */
	if (index >= count)
		return 0;

	/* The argument's value. */
	return args[index];
}

/*
 * Appends bytes to the program's output; a run that writes more than the
 * memory limit is stopped.
 */
static int
output_append(
	struct interp *interp,
	const void *data,
	size_t size)
{
	struct ir_interp_result *result;

	/* Appends the bytes. */
	result = interp->result;
	zc_buf_append(&result->output, data, size);

	/* A program that prints without end must not use up the host's memory. */
	if (result->output.length > interp->memory_limit)
		return run_limit(interp, "output limit exceeded");

	/* Succeeded: the bytes are written. */
	return 0;
}

/*
 * Returns the number of the built-in named name, or BUILTIN_ID_NONE.
 */
static enum builtin_id
builtin_find(
	const char *name)
{
	size_t index;
	int difference;

	/* Looks through the table for the name. */
	for (index = 0;
	     index < ZC_COUNTOF(builtin_table);
	     index++) {
		difference = strcmp(name, builtin_table[index].name);
		if (difference == 0)
			return builtin_table[index].id;
	}

	/* No built-in has this name. */
	return BUILTIN_ID_NONE;
}

/*
 * Runs one of the built-in external functions.
 *
 * Returns BUILTIN_DONE with the integer result in *result, BUILTIN_STOPPED
 * when the run ended (exit, abort or a trap), or BUILTIN_UNKNOWN when name
 * is not a built-in.
 */
static int
exec_builtin(
	struct interp *interp,
	const char *name,
	const uint64_t *args,
	unsigned count,
	uint64_t *result)
{
	struct ir_interp_result *run;
	enum builtin_id id;
	uint64_t code;
	int status;

	*result = 0;

	/* Finds which built-in the name is. */
	id = builtin_find(name);

	/* Dispatches by built-in; each returns 0, or 1 when it stopped the run. */
	switch (id) {
	case BUILTIN_ID_PUTCHAR:
		status = builtin_putchar(interp, args, count, result);
		break;

	case BUILTIN_ID_MALLOC:
		status = builtin_malloc(interp, args, count, result);
		break;

	case BUILTIN_ID_FREE:
		status = builtin_free(interp, args, count);
		break;

	case BUILTIN_ID_MEMCPY:
		status = builtin_memcpy(interp, args, count, result);
		break;

	case BUILTIN_ID_MEMSET:
		status = builtin_memset(interp, args, count, result);
		break;

	case BUILTIN_ID_STRLEN:
		status = builtin_strlen(interp, args, count, result);
		break;

	case BUILTIN_ID_PRINTF:
		status = builtin_printf(interp, args, count, result);
		break;

	case BUILTIN_ID_EXIT:
		/* exit ends the run with the argument as the exit code. */
		run = interp->result;
		code = builtin_arg(args, count, 0);
		code = zc_int_wrap(code, 32, 1);
		run->status = IR_INTERP_EXIT;
		run->exit_code = (int)(int64_t)code;
		interp->stopped = 1;
		status = 1;
		break;

	case BUILTIN_ID_ABORT:
		/* abort ends the run with its own status. */
		run = interp->result;
		run->status = IR_INTERP_ABORT;
		interp->stopped = 1;
		status = 1;
		break;

	default:
		return BUILTIN_UNKNOWN;
	}

	/* Tells the caller whether the run goes on. */
	if (status != 0)
		return BUILTIN_STOPPED;

	return BUILTIN_DONE;
}

/*
 * Ends the run with the trap of a built-in called with the wrong types.
 */
static int
trap_builtin_types(
	struct interp *interp,
	const char *name)
{
	struct zc_buf text;
	int stopped;

	/* Builds "built-in <name> called with the wrong types" with a NUL and traps with it. */
	zc_buf_init(&text);
	zc_buf_printf(&text, "built-in %s called with the wrong types", name);
	zc_buf_putc(&text, 0);
	stopped = trap(interp, NULL, (const char *)text.data);
	zc_buf_free(&text);

	/* Reports that the run stopped. */
	return stopped;
}

/*
 * Returns the OpenMP built-in named name, or NULL.
 */
static const struct omp_entry *
omp_find(
	const char *name)
{
	size_t index;
	int difference;

	/* Looks through the table for the name. */
	for (index = 0;
	     index < ZC_COUNTOF(omp_table);
	     index++) {
		difference = strcmp(name, omp_table[index].name);
		if (difference == 0)
			return &omp_table[index];
	}

	/* No OpenMP built-in has this name. */
	return NULL;
}

/*
 * Returns the IR type a signature character stands for.
 */
static enum ir_type
omp_signature_type(
	const struct interp *interp,
	char letter)
{
	/* v void, i 32-bit integer, l 64-bit integer, d double, p pointer. */
	switch (letter) {
	case 'i':
		return IR_I32;

	case 'l':
		return IR_I64;

	case 'd':
		return IR_F64;

	case 'p':
		return interp->pointer_type;

	default:
		break;
	}

	return IR_VOID;
}

/*
 * Returns 1 when the call has the result and argument types the built-in's
 * signature names, so that a declaration that differs from the runtime's is
 * not read as something else.
 */
static int
omp_signature_ok(
	const struct interp *interp,
	const struct omp_entry *entry,
	const struct ir_call *call)
{
	size_t length;
	unsigned index;

	/* The signature holds the result and then one letter per argument. */
	length = strlen(entry->signature);
	if (call->arg_count != length - 1)
		return 0;

	if (call->ret_type != omp_signature_type(interp, entry->signature[0]))
		return 0;

	for (index = 0;
	     index < call->arg_count;
	     index++) {
		if (call->args[index].type != omp_signature_type(interp, entry->signature[index + 1]))
			return 0;
	}

	/* Succeeded: the types are the built-in's. */
	return 1;
}

/*
 * Returns an int result as the bits of a 32-bit register value.
 */
static uint64_t
omp_int_result(
	int32_t number)
{
	/* Wraps through unsigned so that a negative number is its two's complement. */
	return (uint64_t)(uint32_t)number;
}

/*
 * Returns a 32-bit argument as a signed number.
 */
static int32_t
omp_int_argument(
	uint64_t bits)
{
	uint32_t low;

	/* Takes the low 32 bits and reads them as two's complement. */
	low = (uint32_t)(bits & 0xffffffffU);
	if (low > 0x7fffffffU)
		return -(int32_t)(0xffffffffU - low) - 1;

	return (int32_t)low;
}

/*
 * Runs one OpenMP built-in whose call has the right types.
 *
 * The threads of a team run one after another, so worksharing goes to thread
 * 0 and the synchronization does nothing.  An integer result is put in
 * *value and a double result in *fvalue.  Returns 0, or 1 when the run
 * stopped.
 *
 * Procedure referenced: [OMP52] 18.2.1 to 18.2.20 (the thread team and level
 * routines), 18.3.1 (omp_get_proc_bind), 18.7.1 (omp_get_num_procs), 18.10.1
 * and 18.10.2 (the clock), 11.1 and 11.5 (the single and loop constructs).
 */
static int
exec_omp_builtin(
	struct interp *interp,
	const struct omp_entry *entry,
	const uint64_t *args,
	uint64_t *value,
	struct zc_fp *fvalue)
{
	struct interp_frame *frame;
	struct zc_fp numerator;
	struct zc_fp denominator;
	int32_t level;
	int32_t number;
	int32_t chunk;
	int32_t base;
	int stopped;

	frame = interp->frame;
	*value = 0;
	stopped = 0;

	switch (entry->id) {
	case OMP_ID_THREAD_NUM:
	case OMP_ID_GET_THREAD_NUM:
		/* The thread's number in its team, as the calling frame inherited it. */
		*value = omp_int_result(frame->omp_thread);
		break;

	case OMP_ID_TEAM_SIZE:
	case OMP_ID_GET_NUM_THREADS:
		/* The size of the thread's team. */
		*value = omp_int_result(frame->omp_team_size);
		break;

	case OMP_ID_WS_LOOP:
		/* A new loop: its iterations are not given out yet. */
		interp->omp_ws_count = (int64_t)args[0];
		interp->omp_ws_given = 0;
		break;

	case OMP_ID_WS_NEXT:
		stopped = omp_builtin_ws_next(interp, args, value);
		break;

	case OMP_ID_WS_SINGLE:
		/* Thread 0 runs the single construct. */
		if (frame->omp_thread == 0)
			*value = 1;

		break;

	case OMP_ID_NOTHING:
		/* Barriers, reductions, critical, atomic and ordered need no waiting for the other threads. */
		break;

	case OMP_ID_GET_MAX_THREADS:
		*value = omp_int_result(interp->omp_nthreads);
		break;

	case OMP_ID_SET_NUM_THREADS:
		/* A value below 1 leaves nthreads-var as it is. */
		number = omp_int_argument(args[0]);
		if (number >= 1)
			interp->omp_nthreads = number;

		break;

	case OMP_ID_IN_PARALLEL:
		if (frame->omp_active_level > 0)
			*value = 1;

		break;

	case OMP_ID_GET_LEVEL:
		*value = omp_int_result(frame->omp_level);
		break;

	case OMP_ID_GET_ACTIVE_LEVEL:
		*value = omp_int_result(frame->omp_active_level);
		break;

	case OMP_ID_GET_ANCESTOR:
		/* Level 0 is the initial thread, the current level is this thread, the active level's thread is remembered; other levels have one thread. */
		level = omp_int_argument(args[0]);
		if (level < 0 || level > frame->omp_level)
			number = -1;
		else if (level == 0)
			number = 0;
		else if (level == frame->omp_level)
			number = frame->omp_thread;
		else if (level == frame->omp_active_at)
			number = frame->omp_active_thread;
		else
			number = 0;

		*value = omp_int_result(number);
		break;

	case OMP_ID_GET_TEAM_SIZE:
		/* The same levels, by the size of their team. */
		level = omp_int_argument(args[0]);
		if (level < 0 || level > frame->omp_level)
			number = -1;
		else if (level == 0)
			number = 1;
		else if (level == frame->omp_level)
			number = frame->omp_team_size;
		else if (level == frame->omp_active_at)
			number = frame->omp_active_size;
		else
			number = 1;

		*value = omp_int_result(number);
		break;

	case OMP_ID_SET_DYNAMIC:
		/* Any value but 0 is true. */
		interp->omp_dyn = 0;
		if (omp_int_argument(args[0]) != 0)
			interp->omp_dyn = 1;

		break;

	case OMP_ID_GET_DYNAMIC:
		*value = omp_int_result(interp->omp_dyn);
		break;

	case OMP_ID_SET_SCHEDULE:
		/* An unknown kind leaves run-sched-var as it is; auto and a chunk below 1 mean the default chunk. */
		number = omp_int_argument(args[0]);
		chunk = omp_int_argument(args[1]);
		base = (int32_t)((uint32_t)number & 0x7fffffffU);
		if (base >= 1 && base <= 4) {
			interp->omp_sched_kind = (int32_t)(((uint32_t)number & 0x80000000U) | (uint32_t)base);
			interp->omp_sched_chunk = chunk;
			if (base == 4 || chunk < 1)
				interp->omp_sched_chunk = 0;
		}

		break;

	case OMP_ID_GET_SCHEDULE:
		stopped = omp_builtin_get_schedule(interp, args);
		break;

	case OMP_ID_SET_MAX_ACTIVE:
		/* A negative value leaves it as it is; others are cut to what the interpreter supports. */
		number = omp_int_argument(args[0]);
		if (number >= 0) {
			if (number > INTERP_OMP_SUPPORTED_LEVELS)
				number = INTERP_OMP_SUPPORTED_LEVELS;

			interp->omp_max_active_levels = number;
		}

		break;

	case OMP_ID_GET_MAX_ACTIVE:
		*value = omp_int_result(interp->omp_max_active_levels);
		break;

	case OMP_ID_GET_SUPPORTED:
		*value = omp_int_result(INTERP_OMP_SUPPORTED_LEVELS);
		break;

	case OMP_ID_GET_THREAD_LIMIT:
	case OMP_ID_GET_NUM_PROCS:
		/* The processors are as many as the largest team, so that the answer does not depend on the host. */
		*value = omp_int_result(interp->omp_limit);
		break;

	case OMP_ID_GET_PROC_BIND:
		/* omp_proc_bind_false: there is no affinity. */
		*value = 0;
		break;

	case OMP_ID_GET_WTIME:
		/* A step is one nanosecond, so the time is the steps run so far over 10^9. */
		zc_fp_from_int(interp->result->steps, 0, ZC_FP_BINARY64, &numerator);
		zc_fp_from_int(INTERP_NANOSECONDS, 0, ZC_FP_BINARY64, &denominator);
		zc_fp_div(&numerator, &denominator, ZC_FP_BINARY64, fvalue);
		break;

	case OMP_ID_GET_WTICK:
		/* The clock ticks once a nanosecond. */
		zc_fp_from_int(1, 0, ZC_FP_BINARY64, &numerator);
		zc_fp_from_int(INTERP_NANOSECONDS, 0, ZC_FP_BINARY64, &denominator);
		zc_fp_div(&numerator, &denominator, ZC_FP_BINARY64, fvalue);
		break;

	case OMP_ID_LOCK_INIT:
	case OMP_ID_LOCK_DESTROY:
	case OMP_ID_LOCK_SET:
	case OMP_ID_LOCK_UNSET:
	case OMP_ID_LOCK_TEST:
		stopped = omp_lock_op(interp, entry->id, args[0], value);
		break;

	case OMP_ID_NEST_INIT:
	case OMP_ID_NEST_DESTROY:
	case OMP_ID_NEST_SET:
	case OMP_ID_NEST_UNSET:
	case OMP_ID_NEST_TEST:
		stopped = omp_nest_op(interp, entry->id, args[0], value);
		break;
	}

	/* Tells the caller whether the run went on. */
	return stopped;
}

/*
 * Gives the next range of a worksharing loop.
 *
 * Thread 0 takes all the iterations, once per loop: [0, count) is written
 * through the two addresses (8 bytes each, in the target's byte order) and
 * *value is 1.  Any other thread, a second call and an empty loop give 0
 * and write nothing.  Returns 0, or 1 when an address cannot be written.
 */
static int
omp_builtin_ws_next(
	struct interp *interp,
	const uint64_t *args,
	uint64_t *value)
{
	unsigned char *begin_bytes;
	unsigned char *end_bytes;
	int checked;

	/* No range for another thread, a second call or an empty loop. */
	if (interp->frame->omp_thread != 0 || interp->omp_ws_given != 0 || interp->omp_ws_count <= 0)
		return 0;

	/* Both places must be writable before either is written. */
	checked = region_access(interp, args[0], 8, 1, &begin_bytes);
	if (checked != ACCESS_OK)
		return trap_access(interp, NULL, checked, 1);

	checked = region_access(interp, args[1], 8, 1, &end_bytes);
	if (checked != ACCESS_OK)
		return trap_access(interp, NULL, checked, 1);

	/* Gives the whole loop. */
	zc_put_endian(begin_bytes, 0, 8, interp->big_endian);
	zc_put_endian(end_bytes, (uint64_t)interp->omp_ws_count, 8, interp->big_endian);
	interp->omp_ws_given = 1;
	*value = 1;

	/* Succeeded: the range is given. */
	return 0;
}

/*
 * Writes run-sched-var through the two addresses (32-bit integers; an
 * address of 0 is skipped).  Returns 0, or 1 when an address cannot be written.
 */
static int
omp_builtin_get_schedule(
	struct interp *interp,
	const uint64_t *args)
{
	unsigned char *bytes;
	int checked;

	/* The kind first, then the chunk; both are checked before either is written. */
	if (args[0] != 0) {
		checked = region_access(interp, args[0], 4, 1, &bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, NULL, checked, 1);
	}

	if (args[1] != 0) {
		checked = region_access(interp, args[1], 4, 1, &bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, NULL, checked, 1);
	}

	if (args[0] != 0) {
		region_access(interp, args[0], 4, 1, &bytes);
		zc_put_endian(bytes, (uint64_t)(uint32_t)interp->omp_sched_kind, 4, interp->big_endian);
	}

	if (args[1] != 0) {
		region_access(interp, args[1], 4, 1, &bytes);
		zc_put_endian(bytes, (uint64_t)(uint32_t)interp->omp_sched_chunk, 4, interp->big_endian);
	}

	/* Succeeded: the schedule is written. */
	return 0;
}

/*
 * Gives the writable bytes of a lock object, or stops the run.
 *
 * Returns 0 with the bytes, or 1 when the lock is not in memory the program
 * may write.
 */
static int
omp_lock_bytes(
	struct interp *interp,
	uint64_t address,
	unsigned size,
	unsigned char **bytes)
{
	int checked;

	/* Every lock routine may write the lock. */
	checked = region_access(interp, address, size, 1, bytes);
	if (checked != ACCESS_OK)
		return trap_access(interp, NULL, checked, 1);

	return 0;
}

/*
 * Runs a simple lock routine.
 *
 * The state is the first 4 bytes of the lock (LOCK_UNINITIALIZED,
 * LOCK_FREE, LOCK_SET).  The threads of a team run one after another, so a
 * lock that is set stays set until its own thread unsets it: setting it
 * again would wait for ever, which stops the run.  Returns 0, or 1 when the
 * run stopped.
 *
 * Procedure referenced: [OMP52] 18.9.1 to 18.9.6 (the lock routines).
 */
static int
omp_lock_op(
	struct interp *interp,
	enum omp_id id,
	uint64_t address,
	uint64_t *value)
{
	unsigned char *bytes;
	uint64_t state;
	int stopped;

	stopped = omp_lock_bytes(interp, address, 4, &bytes);
	if (stopped != 0)
		return 1;

	state = zc_get_endian(bytes, 4, interp->big_endian);

	/* Every routine but init needs an initialized lock; destroy and unset report their own misuse. */
	if (id == OMP_ID_LOCK_INIT) {
		zc_put_endian(bytes, LOCK_FREE, 4, interp->big_endian);
		return 0;
	}

	if (id == OMP_ID_LOCK_DESTROY) {
		if (state == LOCK_SET)
			return trap(interp, NULL, "omp_destroy_lock of a locked lock");

		zc_put_endian(bytes, LOCK_UNINITIALIZED, 4, interp->big_endian);
		return 0;
	}

	if (id == OMP_ID_LOCK_UNSET) {
		if (state != LOCK_SET)
			return trap(interp, NULL, "omp_unset_lock of a lock that is not set");

		zc_put_endian(bytes, LOCK_FREE, 4, interp->big_endian);
		return 0;
	}

	if (state == LOCK_UNINITIALIZED)
		return trap(interp, NULL, "omp lock used before omp_init_lock");

	/* A set waits for a free lock, which no running thread can give; a test says no. */
	if (id == OMP_ID_LOCK_SET) {
		if (state == LOCK_SET)
			return trap(interp, NULL, "omp_set_lock would wait forever");

		zc_put_endian(bytes, LOCK_SET, 4, interp->big_endian);
		return 0;
	}

	if (state == LOCK_FREE) {
		zc_put_endian(bytes, LOCK_SET, 4, interp->big_endian);
		*value = 1;
	}

	/* Succeeded: the lock routine is done. */
	return 0;
}

/*
 * Runs a nestable lock routine.
 *
 * Beside the state the lock keeps a count (the 4 bytes after the state) and
 * the number of the owner thread (the 4 bytes after the count).  Returns 0,
 * or 1 when the run stopped.
 */
static int
omp_nest_op(
	struct interp *interp,
	enum omp_id id,
	uint64_t address,
	uint64_t *value)
{
	unsigned char *bytes;
	uint64_t state;
	uint64_t count;
	uint64_t owner;
	uint64_t self;
	int stopped;

	stopped = omp_lock_bytes(interp, address, 12, &bytes);
	if (stopped != 0)
		return 1;

	state = zc_get_endian(bytes, 4, interp->big_endian);
	count = zc_get_endian(bytes + 4, 4, interp->big_endian);
	owner = zc_get_endian(bytes + 8, 4, interp->big_endian);
	self = (uint64_t)(uint32_t)interp->frame->omp_thread;

	/* Makes and destroys the lock. */
	if (id == OMP_ID_NEST_INIT) {
		zc_put_endian(bytes, LOCK_FREE, 4, interp->big_endian);
		zc_put_endian(bytes + 4, 0, 4, interp->big_endian);
		zc_put_endian(bytes + 8, 0, 4, interp->big_endian);
		return 0;
	}

	if (id == OMP_ID_NEST_DESTROY) {
		if (state == LOCK_SET)
			return trap(interp, NULL, "omp_destroy_lock of a locked lock");

		zc_put_endian(bytes, LOCK_UNINITIALIZED, 4, interp->big_endian);
		return 0;
	}

	/* An unset takes one away from the owner's count; at 0 the lock is free. */
	if (id == OMP_ID_NEST_UNSET) {
		if (state != LOCK_SET || owner != self)
			return trap(interp, NULL, "omp_unset_lock of a lock that is not set");

		count--;
		zc_put_endian(bytes + 4, count, 4, interp->big_endian);
		if (count == 0)
			zc_put_endian(bytes, LOCK_FREE, 4, interp->big_endian);

		return 0;
	}

	if (state == LOCK_UNINITIALIZED)
		return trap(interp, NULL, "omp lock used before omp_init_lock");

	/* A set or test takes a free lock; the owner adds to the count; another thread's lock does not free while it runs. */
	if (state == LOCK_FREE) {
		zc_put_endian(bytes, LOCK_SET, 4, interp->big_endian);
		zc_put_endian(bytes + 4, 1, 4, interp->big_endian);
		zc_put_endian(bytes + 8, self, 4, interp->big_endian);
		*value = 1;
		return 0;
	}

	if (owner == self) {
		count++;
		zc_put_endian(bytes + 4, count, 4, interp->big_endian);
		*value = count;
		return 0;
	}

	if (id == OMP_ID_NEST_SET)
		return trap(interp, NULL, "omp_set_lock would wait forever");

	/* Succeeded: a test of another thread's lock says no. */
	return 0;
}

/*
 * Runs one thread of a call of __zomp_fork, or ends the fork.
 *
 * The team runs one thread after another: this function starts the body for
 * the next thread and asks interp_block (through omp_repeat) to run the
 * calling instruction again when the body returns; once every thread has run
 * it does nothing, and the frame goes on to the next instruction.  The size of
 * the team is decided when the fork first runs, from the serial flag, the
 * nesting, the requested number and the settings of the run, and does not
 * change until the fork ends.
 *
 * Returns 0, or 1 when the run stopped.
 *
 * Procedure referenced: [OMP52] 10.1.1 (determining the number of threads
 * of a parallel region: num_threads, nthreads-var and thread-limit-var, and
 * a team of 1 for a nested region when the active levels are used up).
 */
static int
exec_omp_fork(
	struct interp *interp,
	struct interp_frame *frame,
	const uint64_t *args,
	unsigned count)
{
	const struct interp_region *region;
	const struct ir_symbol *symbol;
	const struct ir_func *func;
	const struct ir_param *first;
	const struct ir_param *second;
	struct interp_frame *thread;
	uint64_t body_args[2];
	uint64_t body;
	int32_t requested;
	int32_t wanted;
	uint32_t flags;
	uint32_t team;
	int stopped;

	/* The call must carry the body, its context, the requested number and the flags. */
	if (count != INTERP_FORK_ARGS)
		return trap(interp, NULL, "__zomp_fork called with the wrong arguments");

	body = args[0];
	requested = (int32_t)(uint32_t)args[2];
	flags = (uint32_t)args[3];

	/* The first run of the fork decides the size of the team. */
	if (frame->omp_fork_next == 0) {
		wanted = interp->omp_nthreads;
		if (requested > 0)
			wanted = requested;

		if (wanted > interp->omp_limit)
			wanted = interp->omp_limit;

		/* The serial flag, and a region nested in an active one, run as a team of 1. */
		if ((flags & INTERP_FORK_SERIAL) != 0)
			wanted = 1;
		else if (frame->omp_active_level >= interp->omp_max_active_levels)
			wanted = 1;

		frame->omp_fork_team = (uint32_t)wanted;
	}

	team = frame->omp_fork_team;

	/* Every thread has run: the fork is over. */
	if (frame->omp_fork_next >= team) {
		frame->omp_fork_next = 0;
		frame->omp_fork_team = 0;
		return 0;
	}

	/* The body must be a function of the module with a body of its own. */
	region = region_find(interp, body);
	if (region == NULL || region->kind != REGION_FUNCTION || region->base != body)
		return trap(interp, NULL, "call through non-function pointer");

	symbol = ir_symbol_at(interp->module, region->owner);
	func = symbol->func;
	if (func == NULL)
		return trap(interp, NULL, "__zomp_fork body has the wrong type");

	/* Its type is void (pointer, int), because the thread number is the second argument. */
	if (func->params.count != 2 || func->ret_type != IR_VOID)
		return trap(interp, NULL, "__zomp_fork body has the wrong type");

	first = zc_vec_at(&func->params, 0);
	second = zc_vec_at(&func->params, 1);
	if (first->type != interp->pointer_type || second->type != IR_I32)
		return trap(interp, NULL, "__zomp_fork body has the wrong type");

	/*
	 * Starts the body for the next thread.  The body has no floating or
	 * aggregate parameter (checked above), so interp_call reads no floating
	 * argument and the array of them can be NULL.
	 */
	body_args[0] = args[1];
	body_args[1] = frame->omp_fork_next;
	stopped = interp_call(interp, func, body_args, NULL, NULL, frame, NULL, NULL);
	if (stopped != 0)
		return 1;

	/* The new frame is the thread: its number, its team and the levels it is inside. */
	thread = interp->frame;
	thread->omp_thread = (int32_t)frame->omp_fork_next;
	thread->omp_team_size = (int32_t)team;
	thread->omp_level = frame->omp_level + 1;
	if (team > 1) {
		thread->omp_active_level = frame->omp_active_level + 1;
		thread->omp_active_at = thread->omp_level;
		thread->omp_active_thread = thread->omp_thread;
		thread->omp_active_size = (int32_t)team;
	}

	/* This frame runs the fork's call again, for the next thread, when the body returns. */
	frame->omp_fork_next++;
	frame->omp_repeat = 1;

	/* Succeeded: the body is entered. */
	return 0;
}

/*
 * Tells whether a function of the module still holds an OpenMP region: 1 or 0.
 */
static int
module_has_omp_region(
	const struct ir_module *module)
{
	const struct ir_symbol *symbol;
	uint32_t count;
	uint32_t index;

	/* Looks at every defined function. */
	count = ir_symbol_count(module);
	for (index = 0;
	     index < count;
	     index++) {
		symbol = ir_symbol_at(module, index);
		if (symbol->func != NULL && symbol->func->omp_regions.count != 0)
			return 1;
	}

	/* No function has a region. */
	return 0;
}

/*
 * Returns the runtime helper named name, or NULL when it is not one.
 */
static const struct helper_entry *
helper_find(
	const char *name)
{
	size_t index;
	int difference;

	/* Looks through the table for the name. */
	for (index = 0;
	     index < ZC_COUNTOF(helper_table);
	     index++) {
		difference = strcmp(name, helper_table[index].name);
		if (difference == 0)
			return &helper_table[index];
	}

	/* No helper has this name. */
	return NULL;
}

/*
 * Returns the sized atomic function named name, or NULL when it is not one.
 */
static const struct atomic_helper_entry *
atomic_helper_find(
	const char *name)
{
	size_t index;
	int difference;

	/* Looks through the table for the name. */
	for (index = 0;
	     index < ZC_COUNTOF(atomic_helper_table);
	     index++) {
		difference = strcmp(name, atomic_helper_table[index].name);
		if (difference == 0)
			return &atomic_helper_table[index];
	}

	/* No sized atomic function has this name. */
	return NULL;
}

/*
 * Reports whether a call's result and argument types are the shape of the
 * sized atomic function: 1 when they match, 0 otherwise.
 *
 * The address arguments are of the target's pointer type, the order
 * arguments are ints.
 */
static int
atomic_helper_signature_ok(
	const struct interp *interp,
	const struct atomic_helper_entry *helper,
	const struct ir_call *call)
{
	enum ir_type expected[5];
	unsigned count;
	unsigned index;

	/* The address is first in every shape. */
	expected[0] = interp->pointer_type;

	/* The rest of the argument types by shape. */
	switch (helper->form) {
	case ATOMIC_FORM_LOAD:
		expected[1] = IR_I32;
		count = 2;
		break;

	case ATOMIC_FORM_STORE:
	case ATOMIC_FORM_RMW:
		expected[1] = helper->value;
		expected[2] = IR_I32;
		count = 3;
		break;

	default:
		expected[1] = interp->pointer_type;
		expected[2] = helper->value;
		expected[3] = IR_I32;
		expected[4] = IR_I32;
		count = 5;
		break;
	}

	if (call->arg_count != count || call->ret_type != helper->result)
		return 0;

	for (index = 0;
	     index < count;
	     index++) {
		if (call->args[index].type != expected[index])
			return 0;
	}

	/* The types are the function's. */
	return 1;
}

/*
 * Runs a sized atomic function of the C library for the call inst, with the
 * meaning of the instruction it stands for: one thread, the object checked
 * like an atomic load or store, the orders ignored.
 *
 * An integer result goes to *value.  Returns 0, or 1 when the run stopped on
 * a trap (a call of other types than the function takes, an object out of
 * bounds or read-only).
 */
static int
exec_atomic_helper(
	struct interp *interp,
	const struct ir_inst *inst,
	const struct atomic_helper_entry *helper,
	const uint64_t *args,
	uint64_t *value)
{
	unsigned char *bytes;
	unsigned char *expected_bytes;
	uint64_t old;
	uint64_t updated;
	unsigned size;
	int is_write;
	int checked;
	int ok;

	/* A call that does not match the function's types is not run. */
	ok = atomic_helper_signature_ok(interp, helper, inst->call);
	if (!ok)
		return trap_named(interp, inst, "bad call of runtime function", helper->name);

	/* A load reads the object; every other function may write it. */
	size = ir_type_size(helper->value);
	is_write = helper->form != ATOMIC_FORM_LOAD;
	checked = region_access(interp, args[0], size, is_write, &bytes);
	if (checked != ACCESS_OK)
		return trap_access(interp, inst, checked, is_write);

	old = zc_get_endian(bytes, size, interp->big_endian);

	/* Runs by shape; a write keeps the low size bytes of the value. */
	switch (helper->form) {
	case ATOMIC_FORM_LOAD:
		*value = old;
		break;

	case ATOMIC_FORM_STORE:
		zc_put_endian(bytes, args[1], size, interp->big_endian);
		break;

	case ATOMIC_FORM_RMW:
		if (atomic_rmw_value(helper->rmw, old, args[1], &updated) != 0)
			return trap(interp, inst, "unknown atomic operation");

		zc_put_endian(bytes, updated, size, interp->big_endian);
		*value = old;
		break;

	default:
		/* A compare-exchange reads the expected value through its pointer too, and writes the object's value back on a mismatch. */
		checked = region_access(interp, args[1], size, 1, &expected_bytes);
		if (checked != ACCESS_OK)
			return trap_access(interp, inst, checked, 1);

		if (old == zc_get_endian(expected_bytes, size, interp->big_endian)) {
			zc_put_endian(bytes, args[2], size, interp->big_endian);
			*value = 1;
		} else {
			zc_put_endian(expected_bytes, old, size, interp->big_endian);
			*value = 0;
		}

		break;
	}

	/* Succeeded: the function is done. */
	return 0;
}

/*
 * Reports whether a call's result and argument types are the ones the helper
 * takes: 1 when they match, 0 otherwise.
 */
static int
helper_signature_ok(
	const struct helper_entry *helper,
	const struct ir_call *call)
{
	unsigned count;

	/* A helper takes one argument, or two when it has a right type. */
	count = 1;
	if (helper->right != IR_VOID)
		count = 2;

	if (call->arg_count != count)
		return 0;

	if (call->ret_type != helper->result)
		return 0;

	if (call->args[0].type != helper->left)
		return 0;

	if (count == 2 && call->args[1].type != helper->right)
		return 0;

	/* The types are the helper's. */
	return 1;
}

/*
 * Runs a runtime helper for the call inst.
 *
 * An integer result goes to *value and a floating one to *fvalue.  Returns 0,
 * or 1 when the run stopped on a trap: a call with other types than the
 * helper takes, a division by zero or overflow, a shift count of 64 or more
 * and a float that does not fit the integer type trap as the instructions the
 * helper stands for do.
 */
static int
exec_helper(
	struct interp *interp,
	const struct ir_inst *inst,
	const struct helper_entry *helper,
	const uint64_t *args,
	const struct zc_fp *fargs,
	uint64_t *value,
	struct zc_fp *fvalue)
{
	int stopped;
	int ok;

	/* A call that does not match the helper's types is not run. */
	ok = helper_signature_ok(helper, inst->call);
	if (!ok)
		return trap_named(interp, inst, "bad call of runtime function", helper->name);

	/* Dispatches by the kind of the operation. */
	switch (helper->op) {
	case HELPER_SDIV:
	case HELPER_UDIV:
	case HELPER_SREM:
	case HELPER_UREM:
	case HELPER_MUL:
	case HELPER_SHL:
	case HELPER_LSHR:
	case HELPER_ASHR:
		stopped = helper_integer(interp, inst, helper, args, value);
		if (stopped != 0)
			return 1;

		break;

	case HELPER_FPTOSI:
	case HELPER_FPTOUI:
		stopped = helper_to_int(interp, inst, helper, fargs, value);
		if (stopped != 0)
			return 1;

		break;

	case HELPER_FEQ:
	case HELPER_FNE:
	case HELPER_FGE:
	case HELPER_FGT:
	case HELPER_FLE:
	case HELPER_FLT:
		*value = helper_compare(helper, fargs);
		break;

	default:
		/* The arithmetic, the format changes and the integer to floating conversions. */
		helper_float(helper, args, fargs, fvalue);
		break;
	}

	/* Succeeded: the result is in *value or *fvalue. */
	return 0;
}

/*
 * Runs a 64-bit integer helper: division, remainder, multiplication or shift.
 *
 * A shift count is an I32 taken as unsigned.  Returns 0, or 1 after a trap.
 */
static int
helper_integer(
	struct interp *interp,
	const struct ir_inst *inst,
	const struct helper_entry *helper,
	const uint64_t *args,
	uint64_t *value)
{
	enum zc_int_status status;
	enum zc_int_op operation;
	uint64_t left;
	uint64_t right;
	int is_signed;

	/* Chooses the arithmetic operation and whether the operands are signed. */
	is_signed = 0;
	switch (helper->op) {
	case HELPER_SDIV:
		operation = ZC_INT_DIV;
		is_signed = 1;
		break;

	case HELPER_UDIV:
		operation = ZC_INT_DIV;
		break;

	case HELPER_SREM:
		operation = ZC_INT_REM;
		is_signed = 1;
		break;

	case HELPER_UREM:
		operation = ZC_INT_REM;
		break;

	case HELPER_MUL:
		operation = ZC_INT_MUL;
		break;

	case HELPER_SHL:
		operation = ZC_INT_SHL;
		break;

	case HELPER_LSHR:
		operation = ZC_INT_SHR;
		break;

	default:
		/* HELPER_ASHR: the shift fills with the sign bit. */
		operation = ZC_INT_SHR;
		is_signed = 1;
		break;
	}

	/* Reads the operands; the count of a shift is 32 bits wide and never signed. */
	left = zc_int_wrap(args[0], 64, is_signed);
	right = zc_int_wrap(args[1], 64, is_signed);
	if (helper->right == IR_I32)
		right = zc_int_wrap(args[1], 32, 0);

	/* Computes; the status tells a zero divisor, the minimum divided by -1 and a count of 64 or more. */
	status = zc_int_binary(operation, left, right, 64, is_signed, value);
	if (status == ZC_INT_DIVIDE_BY_ZERO)
		return trap(interp, inst, "division by zero");

	if (status == ZC_INT_OVERFLOW)
		return trap(interp, inst, "division overflow");

	if (status == ZC_INT_BAD_SHIFT)
		return trap(interp, inst, "shift count out of range");

	/* Succeeded: *value is the wrapped result. */
	return 0;
}

/*
 * Runs a floating to integer helper, truncating toward zero.
 *
 * Returns 0, or 1 after a trap for a NaN or a value outside the integer type.
 */
static int
helper_to_int(
	struct interp *interp,
	const struct ir_inst *inst,
	const struct helper_entry *helper,
	const struct zc_fp *fargs,
	uint64_t *value)
{
	unsigned status;
	int is_signed;

	/* Converts to the result's width, signed or unsigned. */
	is_signed = (helper->op == HELPER_FPTOSI);
	status = zc_fp_to_int(&fargs[0], type_width(helper->result), is_signed, value);
	if ((status & ZC_FP_INVALID) != 0)
		return trap(interp, inst, "float to integer out of range");

	/* Succeeded: *value holds the integer. */
	return 0;
}

/*
 * Runs a helper with a floating result: the four operations, the change of
 * format and the conversion of an integer.
 *
 * The result is rounded to the result type's format.
 */
static void
helper_float(
	const struct helper_entry *helper,
	const uint64_t *args,
	const struct zc_fp *fargs,
	struct zc_fp *fvalue)
{
	enum zc_fp_format format;
	uint64_t integer;
	int is_signed;

	/* The result's format rounds every result. */
	format = type_format(helper->result);
	switch (helper->op) {
	case HELPER_FADD:
		zc_fp_add(&fargs[0], &fargs[1], format, fvalue);
		break;

	case HELPER_FSUB:
		zc_fp_sub(&fargs[0], &fargs[1], format, fvalue);
		break;

	case HELPER_FMUL:
		zc_fp_mul(&fargs[0], &fargs[1], format, fvalue);
		break;

	case HELPER_FDIV:
		zc_fp_div(&fargs[0], &fargs[1], format, fvalue);
		break;

	case HELPER_SITOFP:
	case HELPER_UITOFP:
		/* The integer is read at its width, signed or unsigned, and converted. */
		is_signed = (helper->op == HELPER_SITOFP);
		integer = zc_int_wrap(args[0], type_width(helper->left), is_signed);
		zc_fp_from_int(integer, is_signed, format, fvalue);
		break;

	default:
		/* HELPER_FPEXT and HELPER_FPTRUNC: the value is converted to the result's format. */
		*fvalue = fargs[0];
		zc_fp_convert(fvalue, type_format(helper->left), format);
		break;
	}
}

/*
 * Runs a comparison helper and returns its int result as 64 bits (the caller
 * wraps it to I32).
 *
 * Equal gives 0.  For eq and ne an unequal or unordered pair gives 1; for ge
 * and gt an unordered pair gives -1 and for le and lt it gives 1, so that the
 * test the caller makes (r >= 0, r > 0, r <= 0, r < 0) is false.
 */
static uint64_t
helper_compare(
	const struct helper_entry *helper,
	const struct zc_fp *fargs)
{
	int order;

	/* Orders the two values; 2 means unordered (a NaN). */
	order = zc_fp_compare(&fargs[0], &fargs[1]);

	/* Chooses the answer by helper. */
	switch (helper->op) {
	case HELPER_FEQ:
	case HELPER_FNE:
		if (order != 0)
			return 1;

		return 0;

	case HELPER_FGE:
	case HELPER_FGT:
		if (order == 2)
			return (uint64_t)(int64_t)-1;

		return (uint64_t)(int64_t)order;

	default:
		/* HELPER_FLE and HELPER_FLT. */
		if (order == 2)
			return 1;

		return (uint64_t)(int64_t)order;
	}
}

/*
 * putchar: appends the low byte to the output and returns it.
 */
static int
builtin_putchar(
	struct interp *interp,
	const uint64_t *args,
	unsigned count,
	uint64_t *result)
{
	unsigned char byte;
	int stopped;

	/* The character is converted to unsigned char first, as C says. */
	byte = (unsigned char)(builtin_arg(args, count, 0) & 0xff);
	stopped = output_append(interp, &byte, 1);
	if (stopped != 0)
		return 1;

	*result = byte;

	/* Succeeded: the character is written. */
	return 0;
}

/*
 * malloc: makes a new heap block, never reusing an address; 0 when the
 * memory limit would be passed.
 */
static int
builtin_malloc(
	struct interp *interp,
	const uint64_t *args,
	unsigned count,
	uint64_t *result)
{
	struct interp_region *region;
	uint64_t size;
	uint64_t room;
	uint64_t base;
	uint64_t used;

	/* A request of 0 bytes still gets a distinct block. */
	size = builtin_arg(args, count, 0);
	room = size;
	if (room == 0)
		room = 1;

	/* A request that would pass the memory limit fails the way malloc does: it returns NULL. */
	used = interp->heap_live + (interp->stack_top - ADDRESS_STACK);
	if (size > interp->memory_limit || used + size > interp->memory_limit) {
		*result = 0;
		return 0;
	}

	/* The heap grows upward through its own address range; running out ends the run. */
	base = zc_align_up(interp->heap_next, 16);
	if (base == 0 || base + room + REGION_GAP >= interp->aux_start)
		return run_limit(interp, "memory limit exceeded");

	region = region_new(interp, REGION_HEAP, base, room);
	interp->heap_next = base + room + REGION_GAP;
	interp->heap_live += size;
	*result = region->base;

	/* Succeeded: the new block's address. */
	return 0;
}

/*
 * free: marks a heap block dead; the block's address is never used again.
 */
static int
builtin_free(
	struct interp *interp,
	const uint64_t *args,
	unsigned count)
{
	struct interp_region *region;
	uint64_t address;

	/* free(NULL) does nothing. */
	address = builtin_arg(args, count, 0);
	if (address == 0)
		return 0;

	/* Only the first byte of a heap block can be freed, and only once. */
	region = region_find(interp, address);
	if (region == NULL || region->kind != REGION_HEAP || region->base != address)
		return trap(interp, NULL, "invalid free");

	if (region->live == 0)
		return trap(interp, NULL, "double free");

	/* The block stays in the list with live 0 so that a later use is caught. */
	region->live = 0;
	if (interp->heap_live >= region->size)
		interp->heap_live -= region->size;
	else
		interp->heap_live = 0;

	free(region->bytes);
	region->bytes = NULL;

	/* Succeeded: the block is freed. */
	return 0;
}

/*
 * memcpy: copies n bytes between checked ranges and returns the destination.
 */
static int
builtin_memcpy(
	struct interp *interp,
	const uint64_t *args,
	unsigned count,
	uint64_t *result)
{
	uint64_t destination;
	uint64_t source;
	uint64_t size;
	int stopped;

	/* Copies the range; the checks and the overlap trap are the same as for the instruction. */
	destination = builtin_arg(args, count, 0);
	source = builtin_arg(args, count, 1);
	size = builtin_arg(args, count, 2);
	stopped = copy_bytes(interp, NULL, destination, source, size);
	if (stopped != 0)
		return 1;

	*result = destination;

	/* Succeeded: the destination is returned. */
	return 0;
}

/*
 * memset: fills n bytes of a checked range and returns the destination.
 */
static int
builtin_memset(
	struct interp *interp,
	const uint64_t *args,
	unsigned count,
	uint64_t *result)
{
	unsigned char *bytes;
	uint64_t destination;
	uint64_t size;
	int checked;

	/* The byte value is the low 8 bits of the second argument. */
	destination = builtin_arg(args, count, 0);
	size = builtin_arg(args, count, 2);
	checked = region_access(interp, destination, size, 1, &bytes);
	if (checked != ACCESS_OK)
		return trap_access(interp, NULL, checked, 1);

	if (size > 0)
		memset(bytes, (int)(builtin_arg(args, count, 1) & 0xff), (size_t)size);

	*result = destination;

	/* Succeeded: the destination is returned. */
	return 0;
}

/*
 * Finds a NUL-terminated string at address and returns a pointer to its first
 * byte and its length.
 *
 * Looks at no more than limit bytes: with a limit, a string without a NUL in
 * that many bytes is returned as long as the limit.  Returns 0, or 1 when the
 * run stopped because the string ran off its region.
 */
static int
read_cstring(
	struct interp *interp,
	uint64_t address,
	uint64_t limit,
	const unsigned char **text,
	uint64_t *length)
{
	struct interp_region *region;
	unsigned char *bytes;
	uint64_t available;
	uint64_t scanned;
	int checked;

	/* The string starts inside a live region. */
	checked = region_access(interp, address, 1, 0, &bytes);
	if (checked != ACCESS_OK)
		return trap_access(interp, NULL, checked, 0);

	region = region_find(interp, address);
	available = region->size - (address - region->base);

	/* Scans for the NUL, but not past the region or the limit. */
	scanned = 0;
	while (scanned < available && scanned < limit && bytes[scanned] != 0)
		scanned++;

	if (scanned == available && scanned < limit)
		return trap(interp, NULL, "load out of bounds");

	*text = bytes;
	*length = scanned;

	/* Succeeded: the string and its length. */
	return 0;
}

/*
 * strlen: the length of a string, which must end inside its region.
 */
static int
builtin_strlen(
	struct interp *interp,
	const uint64_t *args,
	unsigned count,
	uint64_t *result)
{
	const unsigned char *text;
	uint64_t length;
	uint64_t address;
	int stopped;

	/* Scans without a limit. */
	address = builtin_arg(args, count, 0);
	stopped = read_cstring(interp, address, UINT64_MAX, &text, &length);
	if (stopped != 0)
		return 1;

	*result = length;

	/* Succeeded: the length. */
	return 0;
}

/*
 * Appends count copies of one fill byte to the output.
 */
static int
printf_fill(
	struct interp *interp,
	unsigned char fill,
	uint64_t count,
	uint64_t *written)
{
	unsigned char block[64];
	uint64_t chunk;
	int stopped;

	/* Writes the fill in blocks, so that a wide field needs no large buffer. */
	memset(block, fill, sizeof(block));
	while (count > 0) {
		chunk = count;
		if (chunk > sizeof(block))
			chunk = sizeof(block);

		stopped = output_append(interp, block, (size_t)chunk);
		if (stopped != 0)
			return 1;

		count -= chunk;
		*written += chunk;
	}

	/* Succeeded: the fill is written. */
	return 0;
}

/*
 * Appends one padded field of printf output: a prefix (sign or "0x"), zero
 * fill or space fill to the width, and the body.
 */
static int
printf_field(
	struct interp *interp,
	int left,
	int zero,
	uint64_t width,
	const char *prefix,
	size_t prefix_length,
	const unsigned char *body,
	size_t body_length,
	uint64_t *written)
{
	uint64_t total;
	uint64_t pad;
	int stopped;

	/* The padding is whatever the width asks beyond the prefix and the body. */
	total = prefix_length + body_length;
	pad = 0;
	if (width > total)
		pad = width - total;

	/* A right-justified field with space padding starts with the spaces. */
	if (!left && !zero) {
		stopped = printf_fill(interp, ' ', pad, written);
		if (stopped != 0)
			return 1;
	}

	/* The prefix comes next. */
	stopped = output_append(interp, prefix, prefix_length);
	if (stopped != 0)
		return 1;

	*written += prefix_length;

	/* Zero padding goes between the prefix and the digits. */
	if (!left && zero) {
		stopped = printf_fill(interp, '0', pad, written);
		if (stopped != 0)
			return 1;
	}

	/* The body. */
	stopped = output_append(interp, body, body_length);
	if (stopped != 0)
		return 1;

	*written += body_length;

	/* A left-justified field is padded with spaces after the body. */
	if (left) {
		stopped = printf_fill(interp, ' ', pad, written);
		if (stopped != 0)
			return 1;
	}

	/* Succeeded: the field is written. */
	return 0;
}

/*
 * Writes the digits of value in base (8, 10 or 16) into digits, most
 * significant first, and returns how many; 0 gives one digit "0".
 */
static size_t
printf_digits(
	uint64_t value,
	unsigned base,
	int upper,
	char *digits)
{
	const char *alphabet;
	char reversed[24];
	size_t count;
	size_t index;

	/* The digit characters, in the case the conversion asks for. */
	if (upper)
		alphabet = "0123456789ABCDEF";
	else
		alphabet = "0123456789abcdef";

	/* Peels digits off the low end. */
	count = 0;
	if (value == 0) {
		reversed[0] = '0';
		count = 1;
	}

	while (value != 0) {
		reversed[count] = alphabet[value % base];
		value /= base;
		count++;
	}

	/* Puts them in reading order. */
	for (index = 0;
	     index < count;
	     index++)
		digits[index] = reversed[count - 1 - index];

	/* How many digits. */
	return count;
}

/*
 * Runs the printf subset into the result's output.
 *
 * The conversions are %d %i %u %x %X %o %c %s %p and %%, with the flags "-"
 * and "0", a decimal width, a decimal precision and the length "l" (the width
 * of the target's long).  Anything else (including a floating conversion)
 * traps.  The result is the number of bytes written.
 */
static int
builtin_printf(
	struct interp *interp,
	const uint64_t *args,
	unsigned count,
	uint64_t *result)
{
	const unsigned char *format;
	const unsigned char *text;
	uint64_t format_length;
	uint64_t text_length;
	uint64_t position;
	uint64_t written;
	uint64_t width;
	uint64_t precision;
	uint64_t value;
	uint64_t magnitude;
	uint64_t string_limit;
	unsigned argument;
	unsigned char conversion;
	unsigned char byte;
	char digits[32];
	char padded[PRINTF_FIELD_MAX + 32];
	const char *prefix;
	size_t prefix_length;
	size_t digit_count;
	size_t zeros;
	unsigned base;
	int left;
	int zero;
	int long_value;
	int has_precision;
	int is_signed;
	int negative;
	int upper;
	int stopped;

	/* Reads the format string; the arguments after it are consumed by the conversions. */
	stopped = read_cstring(interp, builtin_arg(args, count, 0), UINT64_MAX, &format, &format_length);
	if (stopped != 0)
		return 1;

	written = 0;
	argument = 1;
	position = 0;

	/* Walks the format: ordinary text is copied, "%" starts a conversion. */
	while (position < format_length) {
		byte = format[position];
		if (byte != '%') {
			stopped = output_append(interp, &byte, 1);
			if (stopped != 0)
				return 1;

			written++;
			position++;
			continue;
		}

		/* Reads the flags "-" and "0". */
		position++;
		left = 0;
		zero = 0;
		while (position < format_length && (format[position] == '-' || format[position] == '0')) {
			if (format[position] == '-')
				left = 1;
			else
				zero = 1;

			position++;
		}

		/* Reads the decimal width. */
		width = 0;
		while (position < format_length && format[position] >= '0' && format[position] <= '9') {
			width = width * 10 + (uint64_t)(format[position] - '0');
			if (width > PRINTF_FIELD_MAX)
				return trap(interp, NULL, "unsupported printf conversion");

			position++;
		}

		/* Reads the precision: "." and decimal digits, no digits meaning 0. */
		has_precision = 0;
		precision = 0;
		if (position < format_length && format[position] == '.') {
			has_precision = 1;
			position++;
			while (position < format_length && format[position] >= '0' && format[position] <= '9') {
				precision = precision * 10 + (uint64_t)(format[position] - '0');
				if (precision > PRINTF_FIELD_MAX)
					return trap(interp, NULL, "unsupported printf conversion");

				position++;
			}
		}

		/* Reads the length "l". */
		long_value = 0;
		if (position < format_length && format[position] == 'l') {
			long_value = 1;
			position++;
		}

		/* A format that ends inside a conversion is not one we know. */
		if (position >= format_length)
			return trap(interp, NULL, "unsupported printf conversion");

		conversion = format[position];
		position++;

		/* "%%" prints a percent sign and takes no argument. */
		if (conversion == '%') {
			byte = '%';
			stopped = output_append(interp, &byte, 1);
			if (stopped != 0)
				return 1;

			written++;
			continue;
		}

		/* Takes the next argument. */
		value = builtin_arg(args, count, argument);
		argument++;

		/* Runs the conversion. */
		switch (conversion) {
		case 'd':
		case 'i':
		case 'u':
		case 'x':
		case 'X':
		case 'o':
			/* An integer conversion: signed or unsigned, 32 bits or (with "l") the target's long width. */
			is_signed = (conversion == 'd' || conversion == 'i');
			upper = (conversion == 'X');
			base = 10;
			if (conversion == 'x' || conversion == 'X')
				base = 16;
			else if (conversion == 'o')
				base = 8;

			/* A register holds its value zero-extended; this makes it the C value of the type read. */
			value = zc_int_wrap(value, long_value ? interp->long_width : 32, is_signed);

			negative = 0;
			magnitude = value;
			if (is_signed && (value & ((uint64_t)1 << 63)) != 0) {
				negative = 1;
				magnitude = (uint64_t)0 - value;
			}

			/* The digits, then zeros up to the precision; a zero value with precision 0 prints no digits. */
			digit_count = printf_digits(magnitude, base, upper, digits);
			if (has_precision && precision == 0 && magnitude == 0)
				digit_count = 0;

			zeros = 0;
			if (has_precision && precision > digit_count)
				zeros = (size_t)precision - digit_count;

			memset(padded, '0', zeros);
			memcpy(padded + zeros, digits, digit_count);

			prefix = "";
			prefix_length = 0;
			if (negative) {
				prefix = "-";
				prefix_length = 1;
			}

			/* A precision cancels the "0" flag, as C says. */
			if (has_precision)
				zero = 0;

			stopped = printf_field(interp, left, zero, width, prefix, prefix_length, (const unsigned char *)padded, zeros + digit_count, &written);
			if (stopped != 0)
				return 1;

			break;

		case 'c':
			/* A character: the argument's low byte. */
			byte = (unsigned char)(value & 0xff);
			stopped = printf_field(interp, left, 0, width, "", 0, &byte, 1, &written);
			if (stopped != 0)
				return 1;

			break;

		case 's':
			/* A string, cut to the precision when there is one. */
			string_limit = UINT64_MAX;
			if (has_precision)
				string_limit = precision;

			stopped = read_cstring(interp, value, string_limit, &text, &text_length);
			if (stopped != 0)
				return 1;

			stopped = printf_field(interp, left, 0, width, "", 0, text, (size_t)text_length, &written);
			if (stopped != 0)
				return 1;

			break;

		case 'p':
			/* A pointer: "0x" and the interpreted address in hexadecimal. */
			digit_count = printf_digits(value, 16, 0, digits);
			stopped = printf_field(interp, left, 0, width, "0x", 2, (const unsigned char *)digits, digit_count, &written);
			if (stopped != 0)
				return 1;

			break;

		default:
			return trap(interp, NULL, "unsupported printf conversion");
		}
	}

	*result = written;

	/* Succeeded: the number of bytes written. */
	return 0;
}

/*
 * Builds the argv block: the pointer array and each string in a region of
 * its own, in the ARGV area.
 *
 * Returns 0 and the array's address, or 1 when the run stopped.
 */
static int
build_argv(
	struct interp *interp,
	int argc,
	const char *const *argv,
	uint64_t *address)
{
	struct interp_region *array;
	struct interp_region *string;
	uint64_t next;
	uint64_t length;
	int index;

	/* The array holds one pointer per argument and a final NULL. */
	array = region_new(interp, REGION_ARGV, ADDRESS_ARGV, ((uint64_t)argc + 1) * interp->pointer_size);
	*address = array->base;
	next = zc_align_up(array->base + array->size + REGION_GAP, 16);

	/* Each string is copied into a region of its own and its address stored in the array. */
	for (index = 0;
	     index < argc;
	     index++) {
		length = (uint64_t)strlen(argv[index]) + 1;
		if (length > interp->memory_limit)
			return run_limit(interp, "memory limit exceeded");

		string = region_new(interp, REGION_ARGV, next, length);
		memcpy(string->bytes, argv[index], (size_t)length);
		zc_put_endian(array->bytes + (size_t)index * interp->pointer_size, string->base, interp->pointer_size, interp->big_endian);
		next = zc_align_up(next + length + REGION_GAP, 16);
	}

	/* Succeeded: the block is built. */
	return 0;
}
