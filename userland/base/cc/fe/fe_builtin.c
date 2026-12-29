/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The builtins and attributes of the extension set: __attribute__ lists,
 * the function-like builtins (byte swaps, infinities and NaNs, alloca,
 * expect, the atomic builtins), and their typing and IR.
 *
 * An __attribute__ list is read where a declaration allows it (among the
 * specifiers, after a declarator, after a tag keyword and after a tag's
 * closing brace) into a struct fe_attrs that the declaration then gives to a
 * symbol or to a tag, and where a statement starts or follows a label, which
 * reads only fallthrough from it.  The name of an attribute is looked up with one pair of
 * leading and trailing underscores removed.  Attributes that matter are
 * packed, aligned, weak, visibility, section, used and noreturn; others that
 * only describe a function to a warning pass are read and dropped.  An
 * attribute that changes what the program means and that this compiler does
 * not carry out (ifunc, naked, cleanup and the others of
 * unsupported_attribute_table) is an error, and any other name is warned
 * about and read past.  A builtin is typed from the
 * argument list of a call to a name that begins with __builtin_: the
 * infinities and NaNs fold to floating constants, the byte swaps and
 * alloca and expect stay as builtin calls for the IR generator.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/*
 * The bit-count builtins are found by their distance from the first of them (the family and the width), so the 15 must be in a row in the enum.
 */
typedef char bits_builtins_are_in_a_row[(FE_BUILTIN_FFSLL - FE_BUILTIN_CLZ == 14) ? 1 : -1];

/*
 * The targets on which an attribute the compiler does not carry out changes
 * the program: a set of architectures.  An attribute that names a calling
 * convention or a register rule of one processor means nothing on another,
 * where it is only warned about.
 */
#define ON_X86_64	(1U << ZC_ARCH_X86_64)
#define ON_ARM64	(1U << ZC_ARCH_ARM64)
#define ON_RISCV64	(1U << ZC_ARCH_RISCV64)
#define ON_I386		(1U << ZC_ARCH_I386)
#define ON_PPC32	(1U << ZC_ARCH_PPC32)
#define ON_PPC64	(1U << ZC_ARCH_PPC64)
#define ON_M68K		(1U << ZC_ARCH_M68K)
#define ON_X86		(ON_X86_64 | ON_I386)
#define ON_ANY		(ON_X86 | ON_ARM64 | ON_RISCV64 | ON_PPC32 | ON_PPC64 | ON_M68K)

/*
 * How such an attribute may be spelled: in __attribute__ and after gnu::, or
 * after one of the other prefixes of the standard syntax.
 */
#define SPELLED_GNU	1U
#define SPELLED_CLANG	2U
#define SPELLED_ARM	4U
#define SPELLED_RISCV	8U

/*
 * How an attribute name is treated once its underscores are stripped.
 *
 * Most change the object or the type; unused marks the declaration as meant
 * to stay unused, deprecated makes each use of the name warn, fallthrough
 * and assume are statements, and an ignored one is read and has no effect on
 * the code.  gnu_inline is remembered so that a function it would change can
 * be refused, and target is read for the few strings that would change the
 * code.  The attributes that are always refused are in a table of their
 * own.
 */
enum attribute_kind {
	ATTRIBUTE_PACKED,
	ATTRIBUTE_ALIGNED,
	ATTRIBUTE_WEAK,
	ATTRIBUTE_VISIBILITY,
	ATTRIBUTE_SECTION,
	ATTRIBUTE_ALIAS,
	ATTRIBUTE_USED,
	ATTRIBUTE_NORETURN,
	ATTRIBUTE_UNUSED,
	ATTRIBUTE_DEPRECATED,
	ATTRIBUTE_CONSTRUCTOR,
	ATTRIBUTE_DESTRUCTOR,
	ATTRIBUTE_NOINLINE,
	ATTRIBUTE_ALWAYS_INLINE,
	ATTRIBUTE_GNU_INLINE,
	ATTRIBUTE_MS_ABI,
	ATTRIBUTE_SYSV_ABI,
	ATTRIBUTE_REGPARM,
	ATTRIBUTE_FALLTHROUGH,
	ATTRIBUTE_ASSUME,
	ATTRIBUTE_TARGET,
	ATTRIBUTE_RETURNS_TWICE,
	ATTRIBUTE_PERSISTENT,
	ATTRIBUTE_RETAIN,
	ATTRIBUTE_IGNORED
};

/*
 * One name of the attribute table: what the attribute means to the compiler.
 */
struct attribute_entry {
	const char *name;
	enum attribute_kind kind;
};

/*
 * The attributes the front end knows (design table of the extension set).
 *
 * A name that is neither here nor in unsupported_attribute_table is warned
 * about and read past, so a header that carries an attribute of another
 * compiler still parses.  The table is read-only and lives for the whole run.
 */
static const struct attribute_entry attribute_table[] = {
	{ "packed", ATTRIBUTE_PACKED },
	{ "aligned", ATTRIBUTE_ALIGNED },
	{ "weak", ATTRIBUTE_WEAK },
	{ "visibility", ATTRIBUTE_VISIBILITY },
	{ "section", ATTRIBUTE_SECTION },
	{ "persistent", ATTRIBUTE_PERSISTENT },
	{ "retain", ATTRIBUTE_RETAIN },
	{ "used", ATTRIBUTE_USED },
	{ "noreturn", ATTRIBUTE_NORETURN },
	{ "format", ATTRIBUTE_IGNORED },
	{ "format_arg", ATTRIBUTE_IGNORED },
	{ "nonnull", ATTRIBUTE_IGNORED },
	{ "unused", ATTRIBUTE_UNUSED },
	{ "const", ATTRIBUTE_IGNORED },
	{ "pure", ATTRIBUTE_IGNORED },
	{ "malloc", ATTRIBUTE_IGNORED },
	{ "warn_unused_result", ATTRIBUTE_IGNORED },
	{ "deprecated", ATTRIBUTE_DEPRECATED },
	{ "always_inline", ATTRIBUTE_ALWAYS_INLINE },
	{ "noinline", ATTRIBUTE_NOINLINE },
	{ "ms_abi", ATTRIBUTE_MS_ABI },
	{ "sysv_abi", ATTRIBUTE_SYSV_ABI },
	{ "regparm", ATTRIBUTE_REGPARM },
	{ "cold", ATTRIBUTE_IGNORED },
	{ "hot", ATTRIBUTE_IGNORED },
	{ "returns_twice", ATTRIBUTE_RETURNS_TWICE },
	{ "sentinel", ATTRIBUTE_IGNORED },
	/* may_alias asks for access through a type that may alias others; no pass here uses the types to prove that two accesses are different, so the meaning holds without anything done. */
	{ "may_alias", ATTRIBUTE_IGNORED },
	{ "artificial", ATTRIBUTE_IGNORED },
	{ "gnu_inline", ATTRIBUTE_GNU_INLINE },
	{ "leaf", ATTRIBUTE_IGNORED },
	{ "nothrow", ATTRIBUTE_IGNORED },
	{ "flatten", ATTRIBUTE_IGNORED },
	{ "no_sanitize_address", ATTRIBUTE_IGNORED },
	{ "no_sanitize", ATTRIBUTE_IGNORED },
	{ "no_instrument_function", ATTRIBUTE_IGNORED },
	{ "optimize", ATTRIBUTE_IGNORED },
	{ "target", ATTRIBUTE_TARGET },
	{ "returns_nonnull", ATTRIBUTE_IGNORED },
	{ "alloc_size", ATTRIBUTE_IGNORED },
	{ "warning", ATTRIBUTE_IGNORED },
	{ "error", ATTRIBUTE_IGNORED },
	{ "noclone", ATTRIBUTE_IGNORED },
	{ "no_stack_protector", ATTRIBUTE_IGNORED },
	{ "fallthrough", ATTRIBUTE_FALLTHROUGH },
	{ "assume", ATTRIBUTE_ASSUME },
	{ "alias", ATTRIBUTE_ALIAS },
	{ "constructor", ATTRIBUTE_CONSTRUCTOR },
	{ "destructor", ATTRIBUTE_DESTRUCTOR }
};

/*
 * One attribute that changes the code, the layout, the calling convention or
 * the linkage of a program and that this compiler does not carry out.
 */
struct unsupported_attribute {
	const char *name;
	unsigned targets;	/* ON_*: where it has a meaning */
	unsigned spellings;	/* SPELLED_*: how it may be written */
};

/*
 * The attributes that are errors to use, since the program would not mean
 * what it says without them.
 *
 * __has_attribute is 0 for each, so a program that asks first takes its other
 * path.  The table is read-only and lives for the whole run.
 *
 * Values referenced: [GCC attribute documentation] common, x86, AArch64,
 * RISC-V, PowerPC and m68k function, variable and type attributes; [Clang
 * attribute reference] (the attributes with a clang spelling, and the targets
 * the calling conventions belong to); [Arm C Language Extensions] the
 * attributes of the arm prefix.
 */
static const struct unsupported_attribute unsupported_attribute_table[] = {
	/* The function body is not an ordinary one, or is chosen when the program is loaded. */
	{ "ifunc", ON_ANY, SPELLED_GNU },
	{ "naked", ON_ANY, SPELLED_GNU },
	{ "interrupt", ON_X86 | ON_RISCV64 | ON_M68K, SPELLED_GNU },
	{ "interrupt_handler", ON_M68K, SPELLED_GNU },
	{ "interrupt_thread", ON_M68K, SPELLED_GNU },
	{ "patchable_function_entry", ON_ANY, SPELLED_GNU },
	{ "ms_hook_prologue", ON_X86, SPELLED_GNU },
	{ "force_align_arg_pointer", ON_X86, SPELLED_GNU },
	{ "target_version", ON_ANY, SPELLED_GNU },
	{ "cpu_dispatch", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "cpu_specific", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "strub", ON_ANY, SPELLED_GNU },

	/* A function runs when a variable goes out of scope. */
	{ "cleanup", ON_ANY, SPELLED_GNU },

	/* musttail asks for a call that reuses the frame of its caller; no target makes one here, and an ordinary call in its place would let the stack grow where the program relies on it not to. */
	{ "musttail", ON_ANY, SPELLED_GNU | SPELLED_CLANG },

	/* The type is another one, or is stored in another way. */
	{ "mode", ON_ANY, SPELLED_GNU },
	{ "vector_size", ON_ANY, SPELLED_GNU },
	{ "ext_vector_type", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "neon_vector_type", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "neon_polyvector_type", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "arm_sve_vector_bits", ON_ANY, SPELLED_GNU },
	{ "riscv_rvv_vector_bits", ON_ANY, SPELLED_GNU },
	{ "altivec", ON_PPC32 | ON_PPC64, SPELLED_GNU },
	{ "matrix_type", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "address_space", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "hardbool", ON_ANY, SPELLED_GNU },
	{ "scalar_storage_order", ON_ANY, SPELLED_GNU },
	{ "ms_struct", ON_ANY, SPELLED_GNU },
	{ "transparent_union", ON_ANY, SPELLED_GNU },

	/* The attributes of another declaration, which may be any of the others. */
	{ "copy", ON_ANY, SPELLED_GNU },

	/* The symbol has another name, linkage or place. */
	{ "weakref", ON_ANY, SPELLED_GNU },
	{ "weak_import", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "symver", ON_ANY, SPELLED_GNU },
	{ "selectany", ON_ANY, SPELLED_GNU },
	{ "common", ON_ANY, SPELLED_GNU },
	{ "noinit", ON_ANY, SPELLED_GNU },
	{ "internal_linkage", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "overloadable", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "enable_if", ON_ANY, SPELLED_GNU },

	/* The functions, objects and asm of the file stay in the order they are written in. */
	{ "no_reorder", ON_ANY, SPELLED_GNU },

	/* The function takes one more argument than its declaration has. */
	{ "pass_object_size", ON_ANY, SPELLED_GNU | SPELLED_CLANG },
	{ "pass_dynamic_object_size", ON_ANY, SPELLED_GNU | SPELLED_CLANG },

	/* The arguments are passed, or the registers are kept, by another rule. */
	{ "stdcall", ON_I386, SPELLED_GNU },
	{ "fastcall", ON_I386, SPELLED_GNU },
	{ "thiscall", ON_I386, SPELLED_GNU },
	{ "pascal", ON_I386, SPELLED_GNU | SPELLED_CLANG },
	{ "sseregparm", ON_I386, SPELLED_GNU },
	{ "callee_pop_aggregate_return", ON_I386, SPELLED_GNU },
	{ "vectorcall", ON_X86, SPELLED_GNU | SPELLED_CLANG },
	{ "regcall", ON_X86, SPELLED_GNU },
	{ "intel_ocl_bicc", ON_X86, SPELLED_GNU },
	{ "no_caller_saved_registers", ON_X86, SPELLED_GNU },
	{ "no_callee_saved_registers", ON_X86, SPELLED_GNU },
	{ "preserve_most", ON_X86 | ON_ARM64, SPELLED_GNU | SPELLED_CLANG },
	{ "preserve_all", ON_X86_64 | ON_ARM64, SPELLED_GNU | SPELLED_CLANG },
	{ "preserve_none", ON_X86_64 | ON_ARM64, SPELLED_GNU | SPELLED_CLANG },
	{ "swiftcall", ON_X86 | ON_ARM64 | ON_PPC64, SPELLED_GNU | SPELLED_CLANG },
	{ "swiftasynccall", ON_X86 | ON_ARM64 | ON_PPC64, SPELLED_GNU | SPELLED_CLANG },
	{ "aarch64_vector_pcs", ON_ARM64, SPELLED_GNU | SPELLED_CLANG },
	{ "aarch64_sve_pcs", ON_ARM64, SPELLED_GNU | SPELLED_CLANG },
	{ "riscv_vector_cc", ON_RISCV64, SPELLED_GNU | SPELLED_CLANG },
	{ "riscv_vls_cc", ON_RISCV64, SPELLED_GNU | SPELLED_CLANG },
	{ "vector_cc", ON_RISCV64, SPELLED_RISCV },
	{ "vls_cc", ON_RISCV64, SPELLED_RISCV },
	{ "m68k_rtd", ON_M68K, SPELLED_GNU | SPELLED_CLANG },

	/* The function runs in a mode of the matrix extension of arm64, or shares its state. */
	{ "streaming", ON_ARM64, SPELLED_ARM },
	{ "streaming_compatible", ON_ARM64, SPELLED_ARM },
	{ "locally_streaming", ON_ARM64, SPELLED_ARM },
	{ "new", ON_ARM64, SPELLED_ARM },
	{ "in", ON_ARM64, SPELLED_ARM },
	{ "out", ON_ARM64, SPELLED_ARM },
	{ "inout", ON_ARM64, SPELLED_ARM },
	{ "preserves", ON_ARM64, SPELLED_ARM },
	{ "agnostic", ON_ARM64, SPELLED_ARM }
};

/*
 * One prefix of the standard attribute syntax other than gnu, and the
 * spelling of the table above that it stands for.
 */
struct attribute_prefix {
	const char *prefix;
	unsigned spelling;
};

/*
 * The prefixes whose attributes may be in unsupported_attribute_table.
 *
 * Values referenced: [Clang attribute reference] (clang and _Clang); [Arm C
 * Language Extensions] (arm); [RISC-V C API] (riscv).
 */
static const struct attribute_prefix attribute_prefix_table[] = {
	{ "clang", SPELLED_CLANG },
	{ "_Clang", SPELLED_CLANG },
	{ "arm", SPELLED_ARM },
	{ "__arm__", SPELLED_ARM },
	{ "riscv", SPELLED_RISCV },
	{ "__riscv__", SPELLED_RISCV }
};

/*
 * One visibility the visibility attribute names and the ELF value it stands for.
 */
struct visibility_entry {
	const char *name;
	unsigned value;
};

/*
 * The strings of visibility("...") (the st_other values of the ELF gABI).
 *
 * The table is read-only and lives for the whole run.
 */
static const struct visibility_entry visibility_table[] = {
	{ "default", ZC_STV_DEFAULT },
	{ "hidden", ZC_STV_HIDDEN },
	{ "protected", ZC_STV_PROTECTED },
	{ "internal", ZC_STV_INTERNAL }
};

/*
 * One function-like builtin of the extension set: its name, its number and
 * how many arguments it takes at least; builtin_optional_arguments says how
 * many more it may take.
 */
struct builtin_entry {
	const char *name;
	enum fe_builtin builtin;
	unsigned argument_count;
};

/*
 * The function-like builtins that are typed here.
 *
 * A name is looked up only when it begins with __builtin_, __zcc_atomic_,
 * __atomic_ or __sync_, or is __zcc_complex, the builtin that builds a complex value from its two
 * parts, or is __zcc_unreachable, the builtin the unreachable macro of
 * <stddef.h> expands to.  The __zcc_atomic_ names are the operations of <stdatomic.h>, and the
 * __atomic_ names are the GNU spellings of the same operations.  The
 * table is read-only and lives for the whole run.
 */
static const struct builtin_entry builtin_table[] = {
	{ "__builtin_bswap16", FE_BUILTIN_BSWAP16, 1 },
	{ "__builtin_bswap32", FE_BUILTIN_BSWAP32, 1 },
	{ "__builtin_bswap64", FE_BUILTIN_BSWAP64, 1 },
	{ "__builtin_rotateleft8", FE_BUILTIN_ROTATELEFT8, 2 },
	{ "__builtin_rotateleft16", FE_BUILTIN_ROTATELEFT16, 2 },
	{ "__builtin_rotateleft32", FE_BUILTIN_ROTATELEFT32, 2 },
	{ "__builtin_rotateleft64", FE_BUILTIN_ROTATELEFT64, 2 },
	{ "__builtin_rotateright8", FE_BUILTIN_ROTATERIGHT8, 2 },
	{ "__builtin_rotateright16", FE_BUILTIN_ROTATERIGHT16, 2 },
	{ "__builtin_rotateright32", FE_BUILTIN_ROTATERIGHT32, 2 },
	{ "__builtin_rotateright64", FE_BUILTIN_ROTATERIGHT64, 2 },
	{ "__builtin_bitreverse8", FE_BUILTIN_BITREVERSE8, 1 },
	{ "__builtin_bitreverse16", FE_BUILTIN_BITREVERSE16, 1 },
	{ "__builtin_bitreverse32", FE_BUILTIN_BITREVERSE32, 1 },
	{ "__builtin_bitreverse64", FE_BUILTIN_BITREVERSE64, 1 },
	{ "__builtin_inff", FE_BUILTIN_INFF, 0 },
	{ "__builtin_inf", FE_BUILTIN_INF, 0 },
	{ "__builtin_infl", FE_BUILTIN_INFL, 0 },
	{ "__builtin_huge_valf", FE_BUILTIN_HUGE_VALF, 0 },
	{ "__builtin_huge_val", FE_BUILTIN_HUGE_VAL, 0 },
	{ "__builtin_huge_vall", FE_BUILTIN_HUGE_VALL, 0 },
	{ "__builtin_nanf", FE_BUILTIN_NANF, 1 },
	{ "__builtin_nan", FE_BUILTIN_NAN, 1 },
	{ "__builtin_nanl", FE_BUILTIN_NANL, 1 },
	{ "__builtin_nansf", FE_BUILTIN_NANSF, 1 },
	{ "__builtin_nans", FE_BUILTIN_NANS, 1 },
	{ "__builtin_nansl", FE_BUILTIN_NANSL, 1 },
	{ "__builtin_alloca", FE_BUILTIN_ALLOCA, 1 },
	{ "__builtin_alloca_with_align", FE_BUILTIN_ALLOCA_WITH_ALIGN, 2 },
	{ "__builtin_launder", FE_BUILTIN_LAUNDER, 1 },
	{ "__builtin_expect", FE_BUILTIN_EXPECT, 2 },
	{ "__builtin_constant_p", FE_BUILTIN_CONSTANT_P, 1 },
	{ "__builtin_frame_address", FE_BUILTIN_FRAME_ADDRESS, 1 },
	{ "__builtin_return_address", FE_BUILTIN_RETURN_ADDRESS, 1 },
	{ "__builtin_extract_return_addr", FE_BUILTIN_EXTRACT_RETURN_ADDR, 1 },
	{ "__builtin_frob_return_addr", FE_BUILTIN_FROB_RETURN_ADDR, 1 },
	{ "__builtin_unwind_init", FE_BUILTIN_UNWIND_INIT, 0 },
	{ "__builtin___clear_cache", FE_BUILTIN_CLEAR_CACHE, 2 },
	{ "__builtin_add_overflow", FE_BUILTIN_ADD_OVERFLOW, 3 },
	{ "__builtin_sub_overflow", FE_BUILTIN_SUB_OVERFLOW, 3 },
	{ "__builtin_mul_overflow", FE_BUILTIN_MUL_OVERFLOW, 3 },
	{ "__builtin_sadd_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_saddl_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_saddll_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_ssub_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_ssubl_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_ssubll_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_smul_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_smull_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_smulll_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_uadd_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_uaddl_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_uaddll_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_usub_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_usubl_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_usubll_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_umul_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_umull_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_umulll_overflow", FE_BUILTIN_TYPED_OVERFLOW, 3 },
	{ "__builtin_add_overflow_p", FE_BUILTIN_ADD_OVERFLOW_P, 3 },
	{ "__builtin_sub_overflow_p", FE_BUILTIN_SUB_OVERFLOW_P, 3 },
	{ "__builtin_mul_overflow_p", FE_BUILTIN_MUL_OVERFLOW_P, 3 },
	{ "__zcc_complex", FE_BUILTIN_COMPLEX, 2 },
	{ "__zcc_unreachable", FE_BUILTIN_UNREACHABLE, 0 },
	{ "__builtin_trap", FE_BUILTIN_TRAP, 0 },
	{ "__builtin_debugtrap", FE_BUILTIN_DEBUGTRAP, 0 },
	{ "__builtin_ia32_pause", FE_BUILTIN_IA32_PAUSE, 0 },
	{ "__builtin_flt_rounds", FE_BUILTIN_FLT_ROUNDS, 0 },
	{ "__builtin_unreachable", FE_BUILTIN_UNREACHABLE, 0 },
	{ "__builtin_complex", FE_BUILTIN_COMPLEX, 2 },
	{ "__builtin_expect_with_probability", FE_BUILTIN_EXPECT_PROBABILITY, 3 },
	{ "__builtin_assume_aligned", FE_BUILTIN_ASSUME_ALIGNED, 2 },
	{ "__builtin_assume", FE_BUILTIN_ASSUME, 1 },
	{ "__builtin_prefetch", FE_BUILTIN_PREFETCH, 1 },
	{ "__builtin_object_size", FE_BUILTIN_OBJECT_SIZE, 2 },
	{ "__builtin_dynamic_object_size", FE_BUILTIN_DYNAMIC_OBJECT_SIZE, 2 },
	{ "__builtin_cpu_init", FE_BUILTIN_CPU_INIT, 0 },
	{ "__builtin_cpu_supports", FE_BUILTIN_CPU_SUPPORTS, 1 },
	{ "__builtin_cpu_is", FE_BUILTIN_CPU_IS, 1 },
	{ "__zcc_atomic_load", FE_BUILTIN_ATOMIC_LOAD, 2 },
	{ "__zcc_atomic_store", FE_BUILTIN_ATOMIC_STORE, 3 },
	{ "__zcc_atomic_exchange", FE_BUILTIN_ATOMIC_EXCHANGE, 3 },
	{ "__zcc_atomic_compare_exchange_strong", FE_BUILTIN_ATOMIC_CMPXCHG_STRONG, 5 },
	{ "__zcc_atomic_compare_exchange_weak", FE_BUILTIN_ATOMIC_CMPXCHG_WEAK, 5 },
	{ "__zcc_atomic_fetch_add", FE_BUILTIN_ATOMIC_FETCH_ADD, 3 },
	{ "__zcc_atomic_fetch_sub", FE_BUILTIN_ATOMIC_FETCH_SUB, 3 },
	{ "__zcc_atomic_fetch_and", FE_BUILTIN_ATOMIC_FETCH_AND, 3 },
	{ "__zcc_atomic_fetch_or", FE_BUILTIN_ATOMIC_FETCH_OR, 3 },
	{ "__zcc_atomic_fetch_xor", FE_BUILTIN_ATOMIC_FETCH_XOR, 3 },
	{ "__zcc_atomic_thread_fence", FE_BUILTIN_ATOMIC_THREAD_FENCE, 1 },
	{ "__zcc_atomic_signal_fence", FE_BUILTIN_ATOMIC_SIGNAL_FENCE, 1 },
	{ "__zcc_atomic_is_lock_free", FE_BUILTIN_ATOMIC_IS_LOCK_FREE, 1 },
	{ "__atomic_load_n", FE_BUILTIN_ATOMIC_LOAD, 2 },
	{ "__atomic_store_n", FE_BUILTIN_ATOMIC_STORE, 3 },
	{ "__atomic_exchange_n", FE_BUILTIN_ATOMIC_EXCHANGE, 3 },
	{ "__atomic_compare_exchange_n", FE_BUILTIN_ATOMIC_CMPXCHG_N, 6 },
	{ "__atomic_load", FE_BUILTIN_ATOMIC_LOAD_TO, 3 },
	{ "__atomic_store", FE_BUILTIN_ATOMIC_STORE_FROM, 3 },
	{ "__atomic_exchange", FE_BUILTIN_ATOMIC_EXCHANGE_TO, 4 },
	{ "__atomic_compare_exchange", FE_BUILTIN_ATOMIC_CMPXCHG_FROM, 6 },
	{ "__atomic_test_and_set", FE_BUILTIN_ATOMIC_TEST_AND_SET, 2 },
	{ "__atomic_clear", FE_BUILTIN_ATOMIC_CLEAR, 2 },
	{ "__atomic_fetch_nand", FE_BUILTIN_ATOMIC_FETCH_NAND, 3 },
	{ "__atomic_nand_fetch", FE_BUILTIN_ATOMIC_NAND_FETCH, 3 },
	{ "__atomic_fetch_add", FE_BUILTIN_ATOMIC_FETCH_ADD, 3 },
	{ "__atomic_fetch_sub", FE_BUILTIN_ATOMIC_FETCH_SUB, 3 },
	{ "__atomic_fetch_and", FE_BUILTIN_ATOMIC_FETCH_AND, 3 },
	{ "__atomic_fetch_or", FE_BUILTIN_ATOMIC_FETCH_OR, 3 },
	{ "__atomic_fetch_xor", FE_BUILTIN_ATOMIC_FETCH_XOR, 3 },
	{ "__atomic_add_fetch", FE_BUILTIN_ATOMIC_ADD_FETCH, 3 },
	{ "__atomic_sub_fetch", FE_BUILTIN_ATOMIC_SUB_FETCH, 3 },
	{ "__atomic_and_fetch", FE_BUILTIN_ATOMIC_AND_FETCH, 3 },
	{ "__atomic_or_fetch", FE_BUILTIN_ATOMIC_OR_FETCH, 3 },
	{ "__atomic_xor_fetch", FE_BUILTIN_ATOMIC_XOR_FETCH, 3 },
	{ "__atomic_thread_fence", FE_BUILTIN_ATOMIC_THREAD_FENCE, 1 },
	{ "__atomic_signal_fence", FE_BUILTIN_ATOMIC_SIGNAL_FENCE, 1 },
	{ "__atomic_always_lock_free", FE_BUILTIN_ATOMIC_IS_LOCK_FREE, 2 },
	{ "__atomic_is_lock_free", FE_BUILTIN_ATOMIC_IS_LOCK_FREE, 2 },
	{ "__builtin_clz", FE_BUILTIN_CLZ, 1 },
	{ "__builtin_clzl", FE_BUILTIN_CLZL, 1 },
	{ "__builtin_clzll", FE_BUILTIN_CLZLL, 1 },
	{ "__builtin_ctz", FE_BUILTIN_CTZ, 1 },
	{ "__builtin_ctzl", FE_BUILTIN_CTZL, 1 },
	{ "__builtin_ctzll", FE_BUILTIN_CTZLL, 1 },
	{ "__builtin_popcount", FE_BUILTIN_POPCOUNT, 1 },
	{ "__builtin_popcountl", FE_BUILTIN_POPCOUNTL, 1 },
	{ "__builtin_popcountll", FE_BUILTIN_POPCOUNTLL, 1 },
	{ "__builtin_parity", FE_BUILTIN_PARITY, 1 },
	{ "__builtin_parityl", FE_BUILTIN_PARITYL, 1 },
	{ "__builtin_parityll", FE_BUILTIN_PARITYLL, 1 },
	{ "__builtin_ffs", FE_BUILTIN_FFS, 1 },
	{ "__builtin_ffsl", FE_BUILTIN_FFSL, 1 },
	{ "__builtin_ffsll", FE_BUILTIN_FFSLL, 1 },
	{ "__builtin_clrsb", FE_BUILTIN_CLRSB, 1 },
	{ "__builtin_clrsbl", FE_BUILTIN_CLRSBL, 1 },
	{ "__builtin_clrsbll", FE_BUILTIN_CLRSBLL, 1 },
	{ "__builtin_memcpy", FE_BUILTIN_MEMCPY, 3 },
	{ "__builtin_memmove", FE_BUILTIN_MEMMOVE, 3 },
	{ "__builtin_memset", FE_BUILTIN_MEMSET, 3 },
	{ "__builtin_memcmp", FE_BUILTIN_MEMCMP, 3 },
	{ "__builtin_memchr", FE_BUILTIN_MEMCHR, 3 },
	{ "__builtin_strlen", FE_BUILTIN_STRLEN, 1 },
	{ "__builtin_strcmp", FE_BUILTIN_STRCMP, 2 },
	{ "__builtin_strncmp", FE_BUILTIN_STRNCMP, 3 },
	{ "__builtin_strcpy", FE_BUILTIN_STRCPY, 2 },
	{ "__builtin_strncpy", FE_BUILTIN_STRNCPY, 3 },
	{ "__builtin_strcat", FE_BUILTIN_STRCAT, 2 },
	{ "__builtin_strncat", FE_BUILTIN_STRNCAT, 3 },
	{ "__builtin_strchr", FE_BUILTIN_STRCHR, 2 },
	{ "__builtin_strrchr", FE_BUILTIN_STRRCHR, 2 },
	{ "__builtin_strstr", FE_BUILTIN_STRSTR, 2 },
	{ "__builtin_strspn", FE_BUILTIN_STRSPN, 2 },
	{ "__builtin_strcspn", FE_BUILTIN_STRCSPN, 2 },
	{ "__builtin_strpbrk", FE_BUILTIN_STRPBRK, 2 },
	{ "__builtin_malloc", FE_BUILTIN_MALLOC, 1 },
	{ "__builtin_calloc", FE_BUILTIN_CALLOC, 2 },
	{ "__builtin_realloc", FE_BUILTIN_REALLOC, 2 },
	{ "__builtin_free", FE_BUILTIN_FREE, 1 },
	{ "__builtin_abort", FE_BUILTIN_ABORT, 0 },
	{ "__builtin_exit", FE_BUILTIN_EXIT, 1 },
	{ "__builtin__exit", FE_BUILTIN__EXIT, 1 },
	{ "__builtin_abs", FE_BUILTIN_ABS, 1 },
	{ "__builtin_labs", FE_BUILTIN_LABS, 1 },
	{ "__builtin_llabs", FE_BUILTIN_LLABS, 1 },
	{ "__builtin_printf", FE_BUILTIN_PRINTF, 1 },
	{ "__builtin_fprintf", FE_BUILTIN_FPRINTF, 2 },
	{ "__builtin_sprintf", FE_BUILTIN_SPRINTF, 2 },
	{ "__builtin_snprintf", FE_BUILTIN_SNPRINTF, 3 },
	{ "__builtin_vsnprintf", FE_BUILTIN_VSNPRINTF, 4 },
	{ "__builtin_puts", FE_BUILTIN_PUTS, 1 },
	{ "__builtin_putchar", FE_BUILTIN_PUTCHAR, 1 },
	{ "__builtin_strdup", FE_BUILTIN_STRDUP, 1 },
	{ "__builtin_strndup", FE_BUILTIN_STRNDUP, 2 },
	{ "__builtin_isnan", FE_BUILTIN_ISNAN, 1 },
	{ "__builtin_isinf", FE_BUILTIN_ISINF, 1 },
	{ "__builtin_isfinite", FE_BUILTIN_ISFINITE, 1 },
	{ "__builtin_isnormal", FE_BUILTIN_ISNORMAL, 1 },
	{ "__builtin_signbit", FE_BUILTIN_SIGNBIT, 1 },
	{ "__builtin_signbitf", FE_BUILTIN_SIGNBITF, 1 },
	{ "__builtin_signbitl", FE_BUILTIN_SIGNBITL, 1 },
	{ "__builtin_isinf_sign", FE_BUILTIN_ISINF_SIGN, 1 },
	{ "__builtin_fpclassify", FE_BUILTIN_FPCLASSIFY, 6 },
	{ "__builtin_isgreater", FE_BUILTIN_ISGREATER, 2 },
	{ "__builtin_isgreaterequal", FE_BUILTIN_ISGREATEREQUAL, 2 },
	{ "__builtin_isless", FE_BUILTIN_ISLESS, 2 },
	{ "__builtin_islessequal", FE_BUILTIN_ISLESSEQUAL, 2 },
	{ "__builtin_islessgreater", FE_BUILTIN_ISLESSGREATER, 2 },
	{ "__builtin_isunordered", FE_BUILTIN_ISUNORDERED, 2 },
	{ "__builtin_fabs", FE_BUILTIN_FABS, 1 },
	{ "__builtin_fabsf", FE_BUILTIN_FABSF, 1 },
	{ "__builtin_fabsl", FE_BUILTIN_FABSL, 1 },
	{ "__builtin_copysign", FE_BUILTIN_COPYSIGN, 2 },
	{ "__builtin_copysignf", FE_BUILTIN_COPYSIGNF, 2 },
	{ "__builtin_copysignl", FE_BUILTIN_COPYSIGNL, 2 },
	{ "__builtin_choose_expr", FE_BUILTIN_CHOOSE_EXPR, 3 }
};

/*
 * One typed overflow builtin: its name, the generic overflow operation it
 * turns into, and the integer type of its operands and result pointer.
 */
struct typed_overflow_entry {
	const char *name;
	enum fe_builtin operation;
	enum fe_type_kind type_kind;
};

/*
 * The eighteen typed overflow builtins: signed and unsigned add, sub and mul
 * in int, long and long long widths.
 *
 * The table is read-only and lives for the whole run.
 *
 * Values referenced: the GCC manual "Built-in Functions to Perform
 * Arithmetic with Overflow Checking".
 */
static const struct typed_overflow_entry typed_overflow_table[] = {
	{ "__builtin_sadd_overflow", FE_BUILTIN_ADD_OVERFLOW, FE_TY_INT },
	{ "__builtin_saddl_overflow", FE_BUILTIN_ADD_OVERFLOW, FE_TY_LONG },
	{ "__builtin_saddll_overflow", FE_BUILTIN_ADD_OVERFLOW, FE_TY_LLONG },
	{ "__builtin_ssub_overflow", FE_BUILTIN_SUB_OVERFLOW, FE_TY_INT },
	{ "__builtin_ssubl_overflow", FE_BUILTIN_SUB_OVERFLOW, FE_TY_LONG },
	{ "__builtin_ssubll_overflow", FE_BUILTIN_SUB_OVERFLOW, FE_TY_LLONG },
	{ "__builtin_smul_overflow", FE_BUILTIN_MUL_OVERFLOW, FE_TY_INT },
	{ "__builtin_smull_overflow", FE_BUILTIN_MUL_OVERFLOW, FE_TY_LONG },
	{ "__builtin_smulll_overflow", FE_BUILTIN_MUL_OVERFLOW, FE_TY_LLONG },
	{ "__builtin_uadd_overflow", FE_BUILTIN_ADD_OVERFLOW, FE_TY_UINT },
	{ "__builtin_uaddl_overflow", FE_BUILTIN_ADD_OVERFLOW, FE_TY_ULONG },
	{ "__builtin_uaddll_overflow", FE_BUILTIN_ADD_OVERFLOW, FE_TY_ULLONG },
	{ "__builtin_usub_overflow", FE_BUILTIN_SUB_OVERFLOW, FE_TY_UINT },
	{ "__builtin_usubl_overflow", FE_BUILTIN_SUB_OVERFLOW, FE_TY_ULONG },
	{ "__builtin_usubll_overflow", FE_BUILTIN_SUB_OVERFLOW, FE_TY_ULLONG },
	{ "__builtin_umul_overflow", FE_BUILTIN_MUL_OVERFLOW, FE_TY_UINT },
	{ "__builtin_umull_overflow", FE_BUILTIN_MUL_OVERFLOW, FE_TY_ULONG },
	{ "__builtin_umulll_overflow", FE_BUILTIN_MUL_OVERFLOW, FE_TY_ULLONG }
};

/*
 * One operation of the __sync_ family: the name after __sync_, the atomic
 * builtin that does it, how many values follow the object, and its memory
 * order.
 */
struct sync_entry {
	const char *name;
	enum fe_builtin operation;
	unsigned value_count;
	enum ir_memory_order order;
};

/*
 * The operations of the __sync_ family, which __sync_ names are looked up in.
 *
 * Each orders as seq_cst but the two of a lock: lock_test_and_set acquires
 * and lock_release releases.  A name may end in _1, _2, _4, _8 or _16, the
 * number of bytes of the object, except synchronize, which has no object.
 * The table is read-only and lives for the whole run.
 *
 * Values referenced: the GCC user documentation "Legacy __sync Built-in
 * Functions for Atomic Memory Access".
 */
static const struct sync_entry sync_table[] = {
	{ "fetch_and_add", FE_BUILTIN_ATOMIC_FETCH_ADD, 1, IR_ORDER_SEQ_CST },
	{ "fetch_and_sub", FE_BUILTIN_ATOMIC_FETCH_SUB, 1, IR_ORDER_SEQ_CST },
	{ "fetch_and_or", FE_BUILTIN_ATOMIC_FETCH_OR, 1, IR_ORDER_SEQ_CST },
	{ "fetch_and_and", FE_BUILTIN_ATOMIC_FETCH_AND, 1, IR_ORDER_SEQ_CST },
	{ "fetch_and_xor", FE_BUILTIN_ATOMIC_FETCH_XOR, 1, IR_ORDER_SEQ_CST },
	{ "fetch_and_nand", FE_BUILTIN_ATOMIC_FETCH_NAND, 1, IR_ORDER_SEQ_CST },
	{ "add_and_fetch", FE_BUILTIN_ATOMIC_ADD_FETCH, 1, IR_ORDER_SEQ_CST },
	{ "sub_and_fetch", FE_BUILTIN_ATOMIC_SUB_FETCH, 1, IR_ORDER_SEQ_CST },
	{ "or_and_fetch", FE_BUILTIN_ATOMIC_OR_FETCH, 1, IR_ORDER_SEQ_CST },
	{ "and_and_fetch", FE_BUILTIN_ATOMIC_AND_FETCH, 1, IR_ORDER_SEQ_CST },
	{ "xor_and_fetch", FE_BUILTIN_ATOMIC_XOR_FETCH, 1, IR_ORDER_SEQ_CST },
	{ "nand_and_fetch", FE_BUILTIN_ATOMIC_NAND_FETCH, 1, IR_ORDER_SEQ_CST },
	{ "bool_compare_and_swap", FE_BUILTIN_SYNC_BOOL_CAS, 2, IR_ORDER_SEQ_CST },
	{ "val_compare_and_swap", FE_BUILTIN_SYNC_VAL_CAS, 2, IR_ORDER_SEQ_CST },
	{ "lock_test_and_set", FE_BUILTIN_ATOMIC_EXCHANGE, 1, IR_ORDER_ACQUIRE },
	{ "lock_release", FE_BUILTIN_ATOMIC_STORE, 0, IR_ORDER_RELEASE },
	{ "synchronize", FE_BUILTIN_ATOMIC_THREAD_FENCE, 0, IR_ORDER_SEQ_CST }
};

/*
 * The kinds of type that the library builtins use in their prototypes.
 */
enum library_kind {
	LIBRARY_NONE,
	LIBRARY_VOID,
	LIBRARY_VOID_POINTER,
	LIBRARY_CONST_VOID_POINTER,
	LIBRARY_CHAR_POINTER,
	LIBRARY_CONST_CHAR_POINTER,
	LIBRARY_SIZE,
	LIBRARY_INT,
	LIBRARY_LONG,
	LIBRARY_LLONG,
	LIBRARY_VA_LIST,
	LIBRARY_FPRINTF_FILE
};

/*
 * The most fixed arguments of a function of the library table.
 */
#define LIBRARY_MAX_ARGUMENTS 4

/*
 * One library function that is also a builtin: the builtin, the name of the
 * function it calls, the number of fixed arguments, whether it is variadic,
 * whether it does not return, and the types of its result and its arguments.
 */
struct library_entry {
	enum fe_builtin builtin;
	const char *name;
	unsigned arg_count;
	int variadic;
	int noreturn;
	enum library_kind result;
	enum library_kind arguments[LIBRARY_MAX_ARGUMENTS];
};

/*
 * The library functions that the builtins of the same names call.
 *
 * The table is read-only and lives for the whole run.
 */
static const struct library_entry library_table[] = {
	{ FE_BUILTIN_MEMCPY, "memcpy", 3, 0, 0, LIBRARY_VOID_POINTER, { LIBRARY_VOID_POINTER, LIBRARY_CONST_VOID_POINTER, LIBRARY_SIZE, LIBRARY_NONE } },
	{ FE_BUILTIN_MEMMOVE, "memmove", 3, 0, 0, LIBRARY_VOID_POINTER, { LIBRARY_VOID_POINTER, LIBRARY_CONST_VOID_POINTER, LIBRARY_SIZE, LIBRARY_NONE } },
	{ FE_BUILTIN_MEMSET, "memset", 3, 0, 0, LIBRARY_VOID_POINTER, { LIBRARY_VOID_POINTER, LIBRARY_INT, LIBRARY_SIZE, LIBRARY_NONE } },
	{ FE_BUILTIN_MEMCMP, "memcmp", 3, 0, 0, LIBRARY_INT, { LIBRARY_CONST_VOID_POINTER, LIBRARY_CONST_VOID_POINTER, LIBRARY_SIZE, LIBRARY_NONE } },
	{ FE_BUILTIN_MEMCHR, "memchr", 3, 0, 0, LIBRARY_VOID_POINTER, { LIBRARY_CONST_VOID_POINTER, LIBRARY_INT, LIBRARY_SIZE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRLEN, "strlen", 1, 0, 0, LIBRARY_SIZE, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRCMP, "strcmp", 2, 0, 0, LIBRARY_INT, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRNCMP, "strncmp", 3, 0, 0, LIBRARY_INT, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_SIZE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRCPY, "strcpy", 2, 0, 0, LIBRARY_CHAR_POINTER, { LIBRARY_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRNCPY, "strncpy", 3, 0, 0, LIBRARY_CHAR_POINTER, { LIBRARY_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_SIZE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRCAT, "strcat", 2, 0, 0, LIBRARY_CHAR_POINTER, { LIBRARY_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRNCAT, "strncat", 3, 0, 0, LIBRARY_CHAR_POINTER, { LIBRARY_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_SIZE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRCHR, "strchr", 2, 0, 0, LIBRARY_CHAR_POINTER, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_INT, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRRCHR, "strrchr", 2, 0, 0, LIBRARY_CHAR_POINTER, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_INT, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRSTR, "strstr", 2, 0, 0, LIBRARY_CHAR_POINTER, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRSPN, "strspn", 2, 0, 0, LIBRARY_SIZE, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRCSPN, "strcspn", 2, 0, 0, LIBRARY_SIZE, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRPBRK, "strpbrk", 2, 0, 0, LIBRARY_CHAR_POINTER, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_MALLOC, "malloc", 1, 0, 0, LIBRARY_VOID_POINTER, { LIBRARY_SIZE, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_CALLOC, "calloc", 2, 0, 0, LIBRARY_VOID_POINTER, { LIBRARY_SIZE, LIBRARY_SIZE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_REALLOC, "realloc", 2, 0, 0, LIBRARY_VOID_POINTER, { LIBRARY_VOID_POINTER, LIBRARY_SIZE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_FREE, "free", 1, 0, 0, LIBRARY_VOID, { LIBRARY_VOID_POINTER, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_ABORT, "abort", 0, 0, 1, LIBRARY_VOID, { LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_EXIT, "exit", 1, 0, 1, LIBRARY_VOID, { LIBRARY_INT, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN__EXIT, "_exit", 1, 0, 1, LIBRARY_VOID, { LIBRARY_INT, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_ABS, "abs", 1, 0, 0, LIBRARY_INT, { LIBRARY_INT, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_LABS, "labs", 1, 0, 0, LIBRARY_LONG, { LIBRARY_LONG, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_LLABS, "llabs", 1, 0, 0, LIBRARY_LLONG, { LIBRARY_LLONG, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_PRINTF, "printf", 1, 1, 0, LIBRARY_INT, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_FPRINTF, "fprintf", 2, 1, 0, LIBRARY_INT, { LIBRARY_FPRINTF_FILE, LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_SPRINTF, "sprintf", 2, 1, 0, LIBRARY_INT, { LIBRARY_CHAR_POINTER, LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_SNPRINTF, "snprintf", 3, 1, 0, LIBRARY_INT, { LIBRARY_CHAR_POINTER, LIBRARY_SIZE, LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE } },
	{ FE_BUILTIN_VSNPRINTF, "vsnprintf", 4, 0, 0, LIBRARY_INT, { LIBRARY_CHAR_POINTER, LIBRARY_SIZE, LIBRARY_CONST_CHAR_POINTER, LIBRARY_VA_LIST } },
	{ FE_BUILTIN_PUTS, "puts", 1, 0, 0, LIBRARY_INT, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_PUTCHAR, "putchar", 1, 0, 0, LIBRARY_INT, { LIBRARY_INT, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRDUP, "strdup", 1, 0, 0, LIBRARY_CHAR_POINTER, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_NONE, LIBRARY_NONE, LIBRARY_NONE } },
	{ FE_BUILTIN_STRNDUP, "strndup", 2, 0, 0, LIBRARY_CHAR_POINTER, { LIBRARY_CONST_CHAR_POINTER, LIBRARY_SIZE, LIBRARY_NONE, LIBRARY_NONE } }
};

/*
 * The kinds of type that the functions of <math.h> use in their prototypes.
 *
 * A real kind is the type of the form of the name: float for the f form, long
 * double for the l form and double for the plain one.
 */
enum libm_kind {
	LIBM_NONE,
	LIBM_REAL,
	LIBM_REAL_POINTER,
	LIBM_INT,
	LIBM_INT_POINTER,
	LIBM_LONG,
	LIBM_LONG_LONG
};

/*
 * The most arguments of a function of the libm table.
 */
#define LIBM_MAX_ARGUMENTS 3

/*
 * One function of <math.h> that is also a builtin: the name without its f
 * or l, and the types of its result and its arguments.
 */
struct libm_entry {
	const char *base;
	enum libm_kind result;
	enum libm_kind arguments[LIBM_MAX_ARGUMENTS];
};

/*
 * The functions of <math.h> that __builtin_ plus the name calls, each with its f and l forms.
 *
 * The table is read-only and lives for the whole run.
 */
static const struct libm_entry libm_table[] = {
	{ "sqrt", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "cbrt", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "floor", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "ceil", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "trunc", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "round", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "rint", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "nearbyint", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "logb", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "exp", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "exp2", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "expm1", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "log", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "log2", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "log10", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "log1p", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "sin", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "cos", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "tan", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "asin", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "acos", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "atan", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "sinh", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "cosh", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "tanh", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "asinh", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "acosh", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "atanh", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "erf", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "erfc", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "tgamma", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "lgamma", LIBM_REAL, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "hypot", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_NONE } },
	{ "fmax", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_NONE } },
	{ "fmin", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_NONE } },
	{ "fdim", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_NONE } },
	{ "fmod", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_NONE } },
	{ "remainder", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_NONE } },
	{ "nextafter", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_NONE } },
	{ "pow", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_NONE } },
	{ "atan2", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_NONE } },
	{ "fma", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_REAL } },
	{ "lround", LIBM_LONG, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "lrint", LIBM_LONG, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "llround", LIBM_LONG_LONG, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "llrint", LIBM_LONG_LONG, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "ilogb", LIBM_INT, { LIBM_REAL, LIBM_NONE, LIBM_NONE } },
	{ "ldexp", LIBM_REAL, { LIBM_REAL, LIBM_INT, LIBM_NONE } },
	{ "scalbn", LIBM_REAL, { LIBM_REAL, LIBM_INT, LIBM_NONE } },
	{ "frexp", LIBM_REAL, { LIBM_REAL, LIBM_INT_POINTER, LIBM_NONE } },
	{ "modf", LIBM_REAL, { LIBM_REAL, LIBM_REAL_POINTER, LIBM_NONE } },
	{ "remquo", LIBM_REAL, { LIBM_REAL, LIBM_REAL, LIBM_INT_POINTER } }
};

/*
 * How an object of an atomic builtin is accessed, found from its type.
 *
 * A size of 1, 2, 4 or 8 bytes is accessed by one instruction as the integer
 * of that width; an integer or a pointer is that integer itself, and any
 * other value (a floating number, a structure) is moved through memory.
 * Every other size goes through the generic functions of the library.
 */
struct atomic_shape {
	const struct fe_type *type;	/* the type of the object, without qualifiers */
	uint64_t size;			/* bytes of the object */
	unsigned align;			/* alignment of a temporary that holds it: that of the type, raised to the size when one instruction accesses it */
	unsigned natural_align;		/* alignment of the type, the most that is known of memory the program owns */
	enum ir_type ir_type;		/* IR type of the value: a scalar type, or IR_BLK for an aggregate */
	enum ir_type integer_type;	/* the integer of the same width, for a size that has one */
	int is_lock_free;		/* 1 when one instruction accesses the object */
	int is_direct;			/* 1 when the value is an integer or a pointer, which the instruction takes as it is */
	int is_block;			/* 1 for a structure, a union or a complex number, which are kept in memory */
};

/*
 * What an order is used for: a load and a store accept fewer orders than the
 * other operations do.
 */
enum atomic_order_use {
	ATOMIC_USE_ANY,
	ATOMIC_USE_LOAD,
	ATOMIC_USE_STORE
};

/*
 * The mark of an order that is not a constant in 0 to 5, which is read as
 * the strongest order.  It is above every memory order.
 */
enum atomic_order_limit {
	ATOMIC_ORDER_UNKNOWN = 100
};

static const char *attribute_base_name(struct fe_ctx *ctx, const char *spelling, size_t length);
static const struct unsupported_attribute *find_unsupported_attribute(const char *name, unsigned spelling);
static int parse_attribute_list(struct fe_ctx *ctx, struct fe_attrs *attrs);
static int parse_one_attribute(struct fe_ctx *ctx, struct fe_attrs *attrs);
static int attribute_int_argument(struct fe_ctx *ctx, const char *name, uint64_t *value);
static int attribute_string_argument(struct fe_ctx *ctx, const char *name, const char **value);
static void skip_attribute_arguments(struct fe_ctx *ctx);
static int attribute_no_arguments(struct fe_ctx *ctx, const struct zc_loc *loc, const char *shown);
static void skip_balanced(struct fe_ctx *ctx, unsigned depth);
static int is_punct_next(struct fe_ctx *ctx, enum fe_punct punct);
static void apply_aligned(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, struct fe_attrs *attrs);
static void apply_call_conv(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, unsigned call_conv, struct fe_attrs *attrs);
static void apply_regparm(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, struct fe_attrs *attrs);
static void apply_priority(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, int *has_priority, unsigned *priority);
static void apply_visibility(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, struct fe_attrs *attrs);
static void apply_section(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, struct fe_attrs *attrs);
static void apply_alias(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, struct fe_attrs *attrs);
static void apply_target(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, struct fe_attrs *attrs);
static unsigned read_target_strings(struct fe_ctx *ctx, struct fe_target *target);
static void read_target_words(struct fe_ctx *ctx, const char *text, struct fe_target *target);
static void read_x86_word(const struct fe_ctx *ctx, const char *word, size_t length, struct fe_target *target);
static void read_arm64_word(const char *word, size_t length, struct fe_target *target);
static void carry_out_options_pragma(struct fe_ctx *ctx, const struct fe_pragma *pragma);
static void carry_out_visibility_pragma(struct fe_ctx *ctx, const struct fe_pragma *pragma);
static int parse_pack_number(const struct pp_token *token, unsigned *value);
static int check_pack_align(struct fe_ctx *ctx, const struct zc_loc *loc, unsigned value, int warn);
static int carry_out_pack_push(struct fe_ctx *ctx, const struct fe_pragma *pragma, int warn, unsigned *consumed);
static int carry_out_pack_pop(struct fe_ctx *ctx, const struct fe_pragma *pragma, int warn, unsigned *consumed);
static void carry_out_pack_pragma(struct fe_ctx *ctx, const struct fe_pragma *pragma);
static void target_ask(struct fe_target *target, unsigned lost, unsigned restored);
static const char *target_lost_word(const struct fe_target *target);
static int target_word_in(const char *word, size_t length, const char *const *names, size_t count);
static void apply_assume(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, struct fe_attrs *attrs);
static void apply_deprecated(struct fe_ctx *ctx, const char *name, struct fe_attrs *attrs);
static int is_failed_operand(const struct fe_ctx *ctx, const struct fe_expr *expr);
static int has_linkage_place(enum fe_entity_place place);
static void report_ignored_place(struct fe_ctx *ctx, const struct zc_loc *loc, const char *attribute, const char *name, int from_system);
static int type_arguments(struct fe_ctx *ctx, struct fe_expr *call, int as_values);
static struct fe_expr *convert_integer_argument(struct fe_ctx *ctx, struct fe_expr *call, unsigned index, const struct fe_type *type);
static struct fe_expr *builtin_bswap(struct fe_ctx *ctx, struct fe_expr *call, enum fe_type_kind kind);
static const struct fe_type *fixed_unsigned_type(struct fe_ctx *ctx, unsigned width);
static enum fe_int_const_type fixed_unsigned_const_type(const struct fe_ctx *ctx, unsigned width);
static struct fe_expr *builtin_rotate(struct fe_ctx *ctx, struct fe_expr *call, unsigned width, int is_left);
static int rotate_fold(struct fe_ctx *ctx, const struct fe_expr *call, unsigned width, int is_left, uint64_t *folded);
static int irgen_rotate(struct fe_irgen *gen, const struct fe_expr *call, unsigned width, int is_left, struct fe_value *value);
static struct fe_expr *builtin_bitreverse(struct fe_ctx *ctx, struct fe_expr *call, unsigned width);
static int bitreverse_fold(struct fe_ctx *ctx, const struct fe_expr *call, unsigned width, uint64_t *folded);
static int irgen_bitreverse(struct fe_irgen *gen, const struct fe_expr *call, unsigned width, struct fe_value *value);
static struct fe_expr *builtin_bits(struct fe_ctx *ctx, struct fe_expr *call);
static int bits_fold(struct fe_ctx *ctx, const struct fe_expr *call, uint64_t *folded);
static struct fe_expr *builtin_clrsb(struct fe_ctx *ctx, struct fe_expr *call);
static int clrsb_fold(struct fe_ctx *ctx, const struct fe_expr *call, uint64_t *folded);
static int irgen_clrsb(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static struct ir_operand bits_leading(struct fe_irgen *gen, enum ir_type type, struct ir_operand x);
static struct ir_operand bswap_operand(struct fe_irgen *gen, enum ir_type ir_type, struct ir_operand operand, unsigned bytes);
static struct fe_expr *builtin_library(struct fe_ctx *ctx, struct fe_expr *call);
static int library_fold_abs(struct fe_ctx *ctx, struct fe_expr *call);
static const struct fe_type *library_fprintf_file_type(struct fe_ctx *ctx);
static const struct library_entry *library_find(enum fe_builtin builtin);
static const struct fe_type *library_type(struct fe_ctx *ctx, enum library_kind kind);
static enum ir_ext library_ext(struct fe_ctx *ctx, const struct fe_type *type);
static int irgen_bits(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static struct ir_operand bits_popcount(struct fe_irgen *gen, enum ir_type type, struct ir_operand operand);
static struct ir_operand bits_binary(struct fe_irgen *gen, enum ir_op op, enum ir_type type, struct ir_operand left, struct ir_operand right);
static struct ir_operand bits_trailing(struct fe_irgen *gen, enum ir_type type, struct ir_operand operand);
static int irgen_library(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int irgen_library_block(struct fe_irgen *gen, const struct fe_expr *call, uint64_t length, struct fe_value *value);
static int library_emit_call(struct fe_irgen *gen, const struct fe_expr *call, const char *function, struct fe_value *value);
static const struct libm_entry *libm_find(const char *name, enum fe_type_kind *form);
static const struct fe_type *libm_type(struct fe_ctx *ctx, enum libm_kind kind, enum fe_type_kind form);
static struct fe_expr *builtin_libm(struct fe_ctx *ctx, struct fe_expr *call);
static int irgen_libm(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int is_real_floating(const struct fe_type *type);
static struct fe_expr *convert_real_argument(struct fe_ctx *ctx, struct fe_expr *call, unsigned index, const struct fe_type *type);
static struct fe_expr *builtin_classify(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_choose_expr(struct fe_ctx *ctx, struct fe_expr *call);
static int irgen_classify(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static void parse_nan_payload(const struct fe_string *string, uint64_t *high, uint64_t *low);
static struct fe_expr *float_special(struct fe_ctx *ctx, struct fe_expr *call, enum fe_float_const_type type, int nan_kind);
static struct fe_expr *builtin_alloca(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_alloca_with_align(struct fe_ctx *ctx, struct fe_expr *call);
static int irgen_alloca_with_align(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static struct fe_expr *builtin_launder(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_ia32_pause(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_flt_rounds(struct fe_ctx *ctx, struct fe_expr *call);
static int irgen_debugtrap(struct fe_irgen *gen, struct fe_value *value);
static int irgen_ia32_pause(struct fe_irgen *gen, struct fe_value *value);
static int irgen_flt_rounds(struct fe_irgen *gen, struct fe_value *value);
static void emit_basic_volatile_asm(struct fe_irgen *gen, const char *text);
static struct fe_expr *builtin_expect(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_constant_p(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_frame_address(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_unwind_init(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_clear_cache(struct fe_ctx *ctx, struct fe_expr *call);
static int irgen_clear_cache(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static struct fe_expr *builtin_overflow(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_typed_overflow(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_overflow_p(struct fe_ctx *ctx, struct fe_expr *call);
static int overflow_fold_p(struct fe_ctx *ctx, const struct fe_expr *call, uint64_t *folded);
static int irgen_frame_address(struct fe_irgen *gen, struct fe_value *value);
static int irgen_return_address(struct fe_irgen *gen, struct fe_value *value);
static int irgen_overflow(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int irgen_overflow_core(struct fe_irgen *gen, const struct fe_expr *call, const struct fe_type *target, unsigned bits, int store, struct fe_value *value);
static struct ir_operand overflow_cut(struct fe_irgen *gen, struct ir_operand operand, enum ir_type type);
static struct ir_operand overflow_widen(struct fe_irgen *gen, struct fe_value *operand, int is_signed);
static struct ir_operand overflow_binary(struct fe_irgen *gen, enum ir_op op, struct ir_operand left, struct ir_operand right);
static struct ir_operand overflow_compare(struct fe_irgen *gen, enum ir_cond cond, struct ir_operand left, struct ir_operand right);
static struct ir_operand overflow_select(struct fe_irgen *gen, struct ir_operand mask, struct ir_operand first, struct ir_operand second);
static void overflow_split(struct fe_irgen *gen, struct ir_operand value, int is_signed, struct ir_operand *negative, struct ir_operand *magnitude);
static struct fe_expr *builtin_complex(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_unreachable(struct fe_ctx *ctx, struct fe_expr *call);
static unsigned builtin_optional_arguments(enum fe_builtin builtin);
static int is_address_argument(struct fe_ctx *ctx, const struct fe_expr *argument);
static struct fe_expr *builtin_expect_probability(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_assume_aligned(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_assume(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_prefetch(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_object_size(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_cpu(struct fe_ctx *ctx, struct fe_expr *call);
static int irgen_complex(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int irgen_bswap(struct fe_irgen *gen, const struct fe_expr *call, unsigned bytes, struct fe_value *value);
static int irgen_atomic(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static void atomic_shape_of(struct fe_irgen *gen, const struct fe_expr *call, const struct fe_type *type, struct atomic_shape *shape);
static void atomic_open_block(struct fe_irgen *gen);
static void atomic_set_none(struct fe_value *value);
static void atomic_set_scalar(struct fe_value *value, enum ir_type type, struct ir_operand operand);
static struct ir_operand atomic_address_of(struct fe_irgen *gen, const struct fe_value *address);
static struct ir_operand atomic_temporary(struct fe_irgen *gen, const struct atomic_shape *shape);
static struct ir_operand atomic_to_memory(struct fe_irgen *gen, const struct atomic_shape *shape, const struct fe_value *value);
static void atomic_from_memory(struct fe_irgen *gen, const struct atomic_shape *shape, struct ir_operand address, struct fe_value *value);
static struct ir_operand atomic_to_integer(struct fe_irgen *gen, const struct atomic_shape *shape, const struct fe_value *value);
static void atomic_from_integer(struct fe_irgen *gen, const struct atomic_shape *shape, struct ir_operand integer, struct fe_value *value);
static struct ir_operand atomic_library_call(struct fe_irgen *gen, const char *name, unsigned count, const struct ir_operand *operands, const enum ir_type *types, int returns_bool);
static int atomic_order_read(struct fe_irgen *gen, const struct fe_expr *expr, unsigned *raw);
static enum ir_memory_order atomic_order_of(unsigned raw, enum atomic_order_use use);
static int atomic_order_rank(enum ir_memory_order order);
static int irgen_atomic_load(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int irgen_atomic_store(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int irgen_atomic_compare_exchange(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int irgen_atomic_fetch(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int irgen_atomic_fence(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static const struct fe_type *atomic_pointee(struct fe_ctx *ctx, const struct fe_expr *call, unsigned index);
static struct fe_expr *atomic_value_argument(struct fe_ctx *ctx, const struct fe_expr *call, unsigned index, const struct fe_type *base);
static int atomic_order_arguments(struct fe_ctx *ctx, struct fe_expr *call, unsigned first, unsigned count);
static struct fe_expr *builtin_atomic_fold_lock_free(struct fe_ctx *ctx, struct fe_expr *call);
static int atomic_query_object(struct fe_ctx *ctx, const struct fe_expr *call, const struct fe_type **object);
static struct fe_expr *builtin_atomic_fetch(struct fe_ctx *ctx, struct fe_expr *call, const struct fe_type *base);
static struct fe_expr *builtin_atomic(struct fe_ctx *ctx, struct fe_expr *call);
static int atomic_bitint_is_narrow(const struct fe_type *type, uint64_t size);
static void atomic_refuse_narrow(struct fe_ctx *ctx, const struct fe_expr *call, const struct fe_type *base);
static struct fe_expr *atomic_gnu_operand(struct fe_ctx *ctx, struct fe_expr *call, const struct fe_type *type, int is_pointer_object);
static int atomic_is_gnu_name(const char *name);
static int builtin_atomic_select_cmpxchg(struct fe_ctx *ctx, struct fe_expr *call);
static const struct sync_entry *sync_find(const char *name, unsigned *size);
static unsigned sync_suffix_size(const char *suffix);
static struct fe_expr *builtin_sync(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *atomic_int_node(struct fe_ctx *ctx, const struct fe_expr *call, unsigned number);
static void atomic_check_writable(struct fe_ctx *ctx, const struct fe_expr *call, unsigned index);
static int atomic_access_as(struct fe_ctx *ctx, struct fe_expr *call, enum fe_type_kind kind);
static struct fe_expr *builtin_atomic_flag(struct fe_ctx *ctx, struct fe_expr *call);
static int atomic_memory_pointee(struct fe_ctx *ctx, const struct fe_expr *call, unsigned index, uint64_t *size);
static struct fe_expr *builtin_atomic_memory(struct fe_ctx *ctx, struct fe_expr *call);
static void atomic_compare_orders(unsigned success_raw, unsigned failure_raw, enum ir_memory_order *success, enum ir_memory_order *failure);
static void irgen_atomic_loop(struct fe_irgen *gen, const struct atomic_shape *shape, struct ir_operand object, struct ir_operand operand, enum ir_op operation, int is_inverted, enum ir_memory_order order, int is_new, struct fe_value *value);
static void atomic_loop_load(struct fe_irgen *gen, const struct atomic_shape *shape, struct ir_operand object, struct ir_operand temporary);
static struct ir_operand atomic_loop_exchange(struct fe_irgen *gen, const struct atomic_shape *shape, struct ir_operand object, struct ir_operand temporary, struct ir_operand updated, enum ir_memory_order success, enum ir_memory_order failure);
static int irgen_sync_compare_and_swap(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int irgen_atomic_flag(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int irgen_atomic_memory(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static void irgen_atomic_memory_inline(struct fe_irgen *gen, const struct fe_expr *call, const struct atomic_shape *shape, const struct fe_value *pointers, const enum ir_memory_order *orders, struct fe_value *value);
static struct ir_operand atomic_exchange_expected(struct fe_irgen *gen, const struct atomic_shape *shape, const struct fe_expr *argument, struct ir_operand object, struct ir_operand expected, struct ir_operand desired, enum ir_memory_order success, enum ir_memory_order failure);
static void irgen_atomic_memory_call(struct fe_irgen *gen, const struct fe_expr *call, const struct atomic_shape *shape, const struct fe_value *pointers, const enum ir_memory_order *orders, struct fe_value *value);
static void atomic_memory_access(struct fe_irgen *gen, const struct fe_expr *argument, unsigned *align, unsigned *flags);
static struct ir_operand atomic_memory_load(struct fe_irgen *gen, const struct atomic_shape *shape, const struct fe_expr *argument, struct ir_operand address);
static void atomic_memory_store(struct fe_irgen *gen, const struct atomic_shape *shape, const struct fe_expr *argument, struct ir_operand address, struct ir_operand integer);

/*
 * Reads zero or more __attribute__((...)) lists into attrs: 0, or -1 after a diagnostic.
 *
 * Every list that follows one another is read; the attributes add up in attrs.
 * A mistake in the value of an attribute is reported and the attribute is
 * dropped, and the declaration goes on; only a list that is not written as
 * __attribute__((...)) fails.
 */
int
fe_builtin_parse_attributes(
	struct fe_ctx *ctx,
	struct fe_attrs *attrs)
{
	const struct fe_token *token;
	int failed;
	int status;

	failed = 0;

	/* Reads one list after another for as long as the next token starts one. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_KEYWORD)
			break;

		if (token->keyword != FE_KW_ATTRIBUTE)
			break;

		status = parse_attribute_list(ctx, attrs);
		if (status != 0)
			failed = 1;
	}

	/* Reports that a list was malformed. */
	if (failed != 0)
		return -1;

	/* Succeeded: every list is read. */
	return 0;
}

/* Adds the words of a target that comes after those of into. */
void
fe_builtin_target_append(
	struct fe_target *into,
	const struct fe_target *from)
{
	/* A diagnostic names the last attribute that asked for something it refuses. */
	if (from->lost != 0) {
		into->loc = from->loc;
		into->shown = from->shown;
	}

	target_ask(into, from->lost, from->restored);
}

/*
 * Reports a target attribute or an options pragma that takes the floating-point registers from one function.
 *
 * The registers are chosen for a whole unit, so one function cannot be made
 * without them, and it would use registers that its caller did not save.  In
 * a unit that is made without them already the word asks for nothing more.
 */
void
fe_builtin_refuse_target(
	struct fe_ctx *ctx,
	struct fe_target *target,
	const struct fe_symbol *function)
{
	const char *word;

	/* Nothing in the words would change the code. */
	word = target_lost_word(target);
	if (word == NULL)
		return;

	/* What was judged is not asked for again. */
	target->lost = 0;
	if ((ctx->module->features & ZC_FEAT_GENERAL_REGS_ONLY) != 0)
		return;

	/* An attribute is reported where it stands, and a pragma at the function it applies to. */
	if (target->shown != NULL)
		zc_error(ctx->diag, &target->loc, "attribute '%s(\"%s\")' is not supported; the option -mgeneral-regs-only keeps a whole unit out of the floating-point registers", target->shown, word);
	else
		zc_error(ctx->diag, &function->loc, "'#pragma GCC target(\"%s\")' is not supported for the function '%s'; the option -mgeneral-regs-only keeps a whole unit out of the floating-point registers", word, function->name);
}

/*
 * Carries out the options pragmas passed so far, in the order of the source.
 */
void
fe_builtin_carry_out_options(
	struct fe_ctx *ctx)
{
	struct fe_pragma *pragma;

	/* The tokens of a pragma line being read hold none, and another cannot be read inside it. */
	if (ctx->lexer.array_active != 0)
		return;

	/* Takes them off the list one by one. */
	while (ctx->lexer.options_first != NULL) {
		pragma = ctx->lexer.options_first;
		ctx->lexer.options_first = pragma->next_options;
		carry_out_options_pragma(ctx, pragma);
	}
}

/*
 * Applies packed and aligned attributes to a tag.
 *
 * The layout of a tag is computed when its member list is complete, so the
 * attributes must arrive before that; a tag that is complete already keeps
 * its layout.
 */
void
fe_builtin_apply_record_attrs(
	struct fe_ctx *ctx,
	struct fe_record *record,
	const struct fe_attrs *attrs)
{
	ZC_UNUSED_PARAMETER(ctx);

	/* A tag whose layout is fixed cannot change it. */
	if (record->complete != 0)
		return;

	/* A packed tag places its members with no padding. */
	if (attrs->packed != 0)
		record->packed = 1;

	/* An alignment request only raises the alignment of the tag. */
	if (attrs->aligned > record->forced_align)
		record->forced_align = attrs->aligned;
}

/*
 * Applies weak, visibility, section, used, noinline, always_inline, aligned and noreturn attributes to a symbol.
 *
 * The attributes of a later declaration are added to what the symbol has: a
 * weak or used symbol stays so, the larger alignment wins, the visibility
 * named first is kept, and the later section replaces the earlier one.
 */
void
fe_builtin_apply_symbol_attrs(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol,
	const struct fe_attrs *attrs)
{
	ZC_UNUSED_PARAMETER(ctx);

	/* A weak symbol is linked as a weak definition or reference. */
	if (attrs->weak != 0)
		symbol->attrs.weak = 1;

	/* An object persistent placed keeps its section against a later section attribute. */
	if (attrs->persistent != 0)
		symbol->attrs.persistent = 1;

	/* The visibility goes into the symbol's st_other; the first one named is kept. */
	if (attrs->has_visibility != 0 && symbol->attrs.has_visibility == 0) {
		symbol->attrs.has_visibility = 1;
		symbol->attrs.visibility = attrs->visibility;
	}

	/* The section is where the object or function is placed. */
	if (attrs->section != NULL)
		symbol->attrs.section = attrs->section;

	/* An alias stays one. */
	if (attrs->alias != NULL)
		symbol->attrs.alias = attrs->alias;

	/* A used or retained symbol is kept even when nothing refers to it. */
	if (attrs->used != 0)
		symbol->attrs.used = 1;

	if (attrs->retain != 0)
		symbol->attrs.retain = 1;

	/* The inlining attributes of a function stay with the symbol, so a definition keeps what its earlier declaration said. */
	if (attrs->noinline != 0)
		symbol->attrs.noinline = 1;

	if (attrs->always_inline != 0)
		symbol->attrs.always_inline = 1;

	if (attrs->gnu_inline != 0)
		symbol->attrs.gnu_inline = 1;

	/* The alignment of an object only grows. */
	if (attrs->aligned > symbol->attrs.aligned)
		symbol->attrs.aligned = attrs->aligned;

	/* A function that does not return is marked for its callers too. */
	if (attrs->noreturn != 0) {
		symbol->attrs.noreturn = 1;
		symbol->is_noreturn = 1;
	}

	/* A function after which the program continues twice stays one. */
	if (attrs->returns_twice != 0)
		symbol->attrs.returns_twice = 1;

	/* A constructor or a destructor is run by the loader. */
	if (attrs->constructor != 0 || attrs->destructor != 0) {
		if (attrs->constructor != 0)
			symbol->attrs.constructor = 1;

		if (attrs->destructor != 0)
			symbol->attrs.destructor = 1;

		if (attrs->has_constructor_priority != 0) {
			symbol->attrs.has_constructor_priority = 1;
			symbol->attrs.constructor_priority = attrs->constructor_priority;
		}

		if (attrs->has_destructor_priority != 0) {
			symbol->attrs.has_destructor_priority = 1;
			symbol->attrs.destructor_priority = attrs->destructor_priority;
		}
	}
}

/*
 * Judges section, persistent, weak, alias, packed, constructor, destructor and
 * returns_twice by what they were written on: one the place does not take
 * is reported and taken out of attrs.
 *
 * Values referenced: the diagnostics of GCC for these attributes on each
 * kind of declaration (an error where the program would not link or place as
 * written, else a warning that the attribute is ignored).
 */
void
fe_builtin_check_place(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	struct fe_attrs *attrs,
	enum fe_entity_place place,
	const char *name,
	int from_system)
{
	int linked;

	linked = has_linkage_place(place);

	/* A section places a function or an object of static storage; a tag ignores it, anything else is wrong. */
	if (attrs->section != NULL && linked == 0 && place != FE_PLACE_STATIC_LOCAL) {
		if (place == FE_PLACE_TAG)
			report_ignored_place(ctx, loc, "section", name, from_system);
		else
			zc_error(ctx->diag, loc, "the 'section' attribute cannot be applied to '%s'", name);

		attrs->section = NULL;
	}

	/* persistent places only an object of static storage, so anything else is left where it would be. */
	if (attrs->persistent != 0 &&
	    place != FE_PLACE_EXTERNAL_OBJECT &&
	    place != FE_PLACE_INTERNAL_OBJECT &&
	    place != FE_PLACE_STATIC_LOCAL) {
		report_ignored_place(ctx, loc, "persistent", name, from_system);
		attrs->persistent = 0;
	}

	/* A weak symbol has to have external linkage. */
	if (attrs->weak != 0 && place != FE_PLACE_EXTERNAL_FUNCTION && place != FE_PLACE_EXTERNAL_OBJECT) {
		if (place == FE_PLACE_INTERNAL_FUNCTION ||
		    place == FE_PLACE_INTERNAL_OBJECT ||
		    place == FE_PLACE_STATIC_LOCAL ||
		    place == FE_PLACE_AUTOMATIC)
			zc_error(ctx->diag, loc, "the 'weak' attribute needs external linkage, which '%s' does not have", name);
		else
			report_ignored_place(ctx, loc, "weak", name, from_system);

		attrs->weak = 0;
	}

	/* An alias is a symbol of its own, which an object of a block is not; the check of the file's aliases judges the others. */
	if (attrs->alias != NULL && linked == 0) {
		if (place == FE_PLACE_STATIC_LOCAL || place == FE_PLACE_AUTOMATIC)
			zc_error(ctx->diag, loc, "the local variable '%s' cannot be an alias", name);
		else
			report_ignored_place(ctx, loc, "alias", name, from_system);

		attrs->alias = NULL;
	}

	/* packed lays out only a tag and a member. */
	if (attrs->packed != 0 && place != FE_PLACE_MEMBER && place != FE_PLACE_TAG) {
		report_ignored_place(ctx, loc, "packed", name, from_system);
		attrs->packed = 0;
	}

	/* The loader runs a constructor or a destructor, and a caller sees returns_twice, only of a function. */
	if (place != FE_PLACE_EXTERNAL_FUNCTION && place != FE_PLACE_INTERNAL_FUNCTION) {
		if (attrs->constructor != 0) {
			report_ignored_place(ctx, loc, "constructor", name, from_system);
			attrs->constructor = 0;
			attrs->has_constructor_priority = 0;
		}

		if (attrs->destructor != 0) {
			report_ignored_place(ctx, loc, "destructor", name, from_system);
			attrs->destructor = 0;
			attrs->has_destructor_priority = 0;
		}

		if (attrs->returns_twice != 0) {
			report_ignored_place(ctx, loc, "returns_twice", name, from_system);
			attrs->returns_twice = 0;
		}
	}
}

/*
 * Decides what persistent asks of one declaration of an object of static
 * storage, after fe_builtin_check_place: placing it in .persistent, or nothing
 * with a warning.
 *
 * Values referenced: the GNU C documentation of the variable attribute
 * persistent (only an initialized object that is not const is placed in
 * .persistent, which the startup code neither clears nor initializes again
 * after a reset) and the diagnostics of GCC.
 */
void
fe_builtin_resolve_persistent(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	struct fe_attrs *attrs,
	const struct fe_attrs *earlier,
	int has_initializer,
	int is_const,
	int is_thread_local,
	const char *name,
	int from_system)
{
	const char *reason;
	int section_first;

	/* Only a stored value that may change is worth keeping over a reset. */
	reason = NULL;
	if (attrs->persistent != 0) {
		if (has_initializer == 0)
			reason = "has no initializer";
		else if (is_const != 0)
			reason = "is const";
		else if (is_thread_local != 0)
			reason = "is thread-local";
	}

	if (reason != NULL) {
		if (from_system == 0)
			zc_warning(ctx->diag, loc, "'persistent' attribute is ignored on '%s', which %s", name, reason);

		attrs->persistent = 0;
	}

	/* A section written first, here or on an earlier declaration, wins over persistent. */
	section_first = 0;
	if (attrs->persistent_after_section != 0)
		section_first = 1;
	else if (earlier != NULL && earlier->persistent == 0 && earlier->section != NULL)
		section_first = 1;

	if (attrs->persistent != 0 && section_first != 0) {
		if (from_system == 0)
			zc_warning(ctx->diag, loc, "'persistent' attribute is ignored on '%s': it conflicts with 'section'", name);

		attrs->persistent = 0;
	}

	/* A section written after persistent, here or on a later declaration, is the one ignored. */
	if (attrs->section != NULL &&
	    (attrs->persistent != 0 ||
	     (earlier != NULL && earlier->persistent != 0))) {
		if (from_system == 0)
			zc_warning(ctx->diag, loc, "'section' attribute is ignored on '%s': it conflicts with 'persistent'", name);

		attrs->section = NULL;
	}

	/* The object is placed where it is neither cleared nor initialized again. */
	if (attrs->persistent != 0)
		attrs->section = pp_intern(ctx->pp, ".persistent", 11);
}

/*
 * FE_BUILTIN_NONE for an ordinary name.
 */
enum fe_builtin
fe_builtin_lookup(
	struct fe_ctx *ctx,
	const char *name)
{
	const struct sync_entry *sync;
	enum fe_type_kind form;
	size_t count;
	size_t index;
	unsigned size;
	int different;

	ZC_UNUSED_PARAMETER(ctx);

	/* Compares the name with each builtin of the table. */
	count = sizeof(builtin_table) / sizeof(builtin_table[0]);
	for (index = 0; index < count; index++) {
		different = strcmp(name, builtin_table[index].name);
		if (different == 0)
			return builtin_table[index].builtin;
	}

	/* A function of <math.h> is a builtin by the name of the function. */
	if (strncmp(name, "__builtin_", 10) == 0) {
		if (libm_find(name, &form) != NULL)
			return FE_BUILTIN_LIBM;
	}

	/* An operation of the __sync_ family, which sema turns into an atomic one. */
	sync = sync_find(name, &size);
	if (sync != NULL)
		return FE_BUILTIN_SYNC;

	/* The name is not a builtin of this compiler. */
	return FE_BUILTIN_NONE;
}

/*
 * The base name of the function of <math.h> at index of the libm table, in
 * table order; NULL when index is past the last one.
 */
const char *
fe_builtin_libm_name(
	size_t index)
{
	size_t count;

	/* An index past the table has no name. */
	count = sizeof(libm_table) / sizeof(libm_table[0]);
	if (index >= count)
		return NULL;

	/* Succeeded: the name of that entry. */
	return libm_table[index].base;
}

/*
 * The name after __sync_ of the operation at index of the sync table, in
 * table order; NULL when index is past the last one.
 */
const char *
fe_builtin_sync_name(
	size_t index)
{
	size_t count;

	/* An index past the table has no name. */
	count = sizeof(sync_table) / sizeof(sync_table[0]);
	if (index >= count)
		return NULL;

	/* Succeeded: the name of that entry. */
	return sync_table[index].name;
}

/*
 * The name of the builtin at index of the table, in table order; NULL when
 * index is past the last one.
 */
const char *
fe_builtin_table_name(
	size_t index)
{
	size_t count;

	/* An index past the table has no name. */
	count = sizeof(builtin_table) / sizeof(builtin_table[0]);
	if (index >= count)
		return NULL;

	/* Succeeded: the name of that entry. */
	return builtin_table[index].name;
}

/*
 * The name of the attribute at index of the attribute table and then of the
 * table of the unsupported ones, in table order; NULL when index is past the
 * last one.  *supported is 0 for an attribute that is, or may be, an error to
 * use, and 1 for every other.
 */
const char *
fe_builtin_attribute_name(
	size_t index,
	int *supported)
{
	size_t count;
	size_t unsupported_count;

	/* The table of the attributes that are read comes first; gnu_inline is an error on a function that is not static. */
	count = sizeof(attribute_table) / sizeof(attribute_table[0]);
	if (index < count) {
		*supported = 1;
		if (attribute_table[index].kind == ATTRIBUTE_GNU_INLINE)
			*supported = 0;

		return attribute_table[index].name;
	}

	/* An index past both tables has no name. */
	unsupported_count = sizeof(unsupported_attribute_table) / sizeof(unsupported_attribute_table[0]);
	if (index - count >= unsupported_count)
		return NULL;

	/* Succeeded: the name of an attribute that is an error to use. */
	*supported = 0;
	return unsupported_attribute_table[index - count].name;
}

/*
 * Tells whether prefix::name, with a prefix other than gnu, is an attribute
 * that changes the program on this target and that the compiler does not
 * carry out: 1 or 0.
 *
 * Such an attribute has to be an error, where any other one with a prefix is
 * ignored without a word.  The name may have the underscores of the __name__
 * form.
 */
int
fe_builtin_prefixed_attribute_unsupported(
	struct fe_ctx *ctx,
	const char *prefix,
	const char *name)
{
	const struct unsupported_attribute *unsupported;
	const char *base;
	size_t count;
	size_t index;
	size_t length;
	unsigned spelling;
	int different;

	/* Finds what the prefix stands for. */
	spelling = 0;
	count = sizeof(attribute_prefix_table) / sizeof(attribute_prefix_table[0]);
	for (index = 0; index < count; index++) {
		different = strcmp(prefix, attribute_prefix_table[index].prefix);
		if (different == 0) {
			spelling = attribute_prefix_table[index].spelling;
			break;
		}
	}

	/* The attributes of any other prefix are not known to change anything. */
	if (spelling == 0)
		return 0;

	/* Looks the name up among the attributes of the prefix. */
	length = strlen(name);
	base = attribute_base_name(ctx, name, length);
	unsupported = find_unsupported_attribute(base, spelling);
	if (unsupported == NULL)
		return 0;

	/* It is ignored where the target has nothing it could change. */
	if ((unsupported->targets & (1U << ctx->target->arch)) == 0)
		return 0;

	/* Succeeded: the program would not mean what it says without it. */
	return 1;
}

/*
 * Types a FE_E_BUILTIN_CALL.
 *
 * The arguments are typed here, since the call node came from a name that was
 * not declared.  The infinities and NaNs fold into floating constants; the
 * other builtins stay builtin calls with their result type.  A wrong number
 * of arguments or an argument of the wrong kind is an error.
 */
struct fe_expr *
fe_builtin_sema(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	const struct builtin_entry *entry;
	const struct libm_entry *libm;
	struct builtin_entry libm_entry;
	struct fe_expr *node;
	enum fe_type_kind form;
	size_t count;
	size_t index;
	unsigned optional;
	int different;
	int as_values;
	int failed;

	/* A __sync_ operation is typed by the table of its family. */
	if (call->builtin == FE_BUILTIN_SYNC) {
		node = builtin_sync(ctx, call);
		return node;
	}

	/* Finds what the table says about this builtin. */
	entry = NULL;
	count = sizeof(builtin_table) / sizeof(builtin_table[0]);
	for (index = 0; index < count; index++) {
		different = strcmp(call->name, builtin_table[index].name);
		if (different == 0)
			entry = &builtin_table[index];
	}

	/* A function of <math.h> is described by the libm table: its name and the number of its arguments. */
	if (entry == NULL && call->builtin == FE_BUILTIN_LIBM) {
		libm = libm_find(call->name, &form);
		if (libm != NULL) {
			libm_entry.name = call->name;
			libm_entry.builtin = FE_BUILTIN_LIBM;
			libm_entry.argument_count = 0;
			for (index = 0; index < LIBM_MAX_ARGUMENTS; index++) {
				if (libm->arguments[index] != LIBM_NONE)
					libm_entry.argument_count++;
			}

			entry = &libm_entry;
		}
	}

	/* A builtin the table does not describe cannot be typed. */
	if (entry == NULL) {
		zc_error(ctx->diag, &call->loc, "unsupported builtin '%s'", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The selection types only the argument it chooses. */
	if (call->builtin == FE_BUILTIN_CHOOSE_EXPR) {
		node = builtin_choose_expr(ctx, call);
		return node;
	}

	/* The string of a NaN builtin or of a cpu query must stay a literal, so only the other arguments become values. */
	as_values = 1;
	if (call->builtin == FE_BUILTIN_NANF ||
	    call->builtin == FE_BUILTIN_NAN ||
	    call->builtin == FE_BUILTIN_NANL ||
	    call->builtin == FE_BUILTIN_NANSF ||
	    call->builtin == FE_BUILTIN_NANS ||
	    call->builtin == FE_BUILTIN_NANSL ||
	    call->builtin == FE_BUILTIN_CPU_SUPPORTS ||
	    call->builtin == FE_BUILTIN_CPU_IS)
		as_values = 0;

	/* Types the arguments, so each mistake in them is reported once. */
	failed = type_arguments(ctx, call, as_values);
	if (failed != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Refuses a call with the wrong number of arguments. */
	if (call->builtin == FE_BUILTIN_PRINTF ||
	    call->builtin == FE_BUILTIN_FPRINTF ||
	    call->builtin == FE_BUILTIN_SPRINTF ||
	    call->builtin == FE_BUILTIN_SNPRINTF) {
		if (call->arg_count < entry->argument_count) {
			zc_error(ctx->diag, &call->loc, "'%s' takes at least %u argument(s), not %u", entry->name, entry->argument_count, call->arg_count);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	} else {
		optional = builtin_optional_arguments(call->builtin);
		if (call->arg_count < entry->argument_count || call->arg_count > entry->argument_count + optional) {
			if (optional == 0)
				zc_error(ctx->diag, &call->loc, "'%s' takes %u argument(s), not %u", entry->name, entry->argument_count, call->arg_count);
			else
				zc_error(ctx->diag, &call->loc, "'%s' takes %u to %u argument(s), not %u", entry->name, entry->argument_count, entry->argument_count + optional, call->arg_count);

			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* Chooses the typing by the builtin. */
	switch (call->builtin) {
	case FE_BUILTIN_BSWAP16:
		node = builtin_bswap(ctx, call, FE_TY_USHORT);
		break;

	case FE_BUILTIN_BSWAP32:
		node = builtin_bswap(ctx, call, FE_TY_UINT);
		break;

	case FE_BUILTIN_BSWAP64:
		/* The 64-bit type: unsigned long where long has 8 bytes, unsigned long long where it has 4. */
		if (ctx->target->size[ZC_CT_LONG] == 8)
			node = builtin_bswap(ctx, call, FE_TY_ULONG);
		else
			node = builtin_bswap(ctx, call, FE_TY_ULLONG);

		break;

	case FE_BUILTIN_ROTATELEFT8:
		node = builtin_rotate(ctx, call, 8, 1);
		break;

	case FE_BUILTIN_ROTATELEFT16:
		node = builtin_rotate(ctx, call, 16, 1);
		break;

	case FE_BUILTIN_ROTATELEFT32:
		node = builtin_rotate(ctx, call, 32, 1);
		break;

	case FE_BUILTIN_ROTATELEFT64:
		node = builtin_rotate(ctx, call, 64, 1);
		break;

	case FE_BUILTIN_ROTATERIGHT8:
		node = builtin_rotate(ctx, call, 8, 0);
		break;

	case FE_BUILTIN_ROTATERIGHT16:
		node = builtin_rotate(ctx, call, 16, 0);
		break;

	case FE_BUILTIN_ROTATERIGHT32:
		node = builtin_rotate(ctx, call, 32, 0);
		break;

	case FE_BUILTIN_ROTATERIGHT64:
		node = builtin_rotate(ctx, call, 64, 0);
		break;

	case FE_BUILTIN_BITREVERSE8:
		node = builtin_bitreverse(ctx, call, 8);
		break;

	case FE_BUILTIN_BITREVERSE16:
		node = builtin_bitreverse(ctx, call, 16);
		break;

	case FE_BUILTIN_BITREVERSE32:
		node = builtin_bitreverse(ctx, call, 32);
		break;

	case FE_BUILTIN_BITREVERSE64:
		node = builtin_bitreverse(ctx, call, 64);
		break;

	case FE_BUILTIN_INFF:
	case FE_BUILTIN_HUGE_VALF:
		node = float_special(ctx, call, FE_FCT_FLOAT, 0);
		break;

	case FE_BUILTIN_INF:
	case FE_BUILTIN_HUGE_VAL:
		node = float_special(ctx, call, FE_FCT_DOUBLE, 0);
		break;

	case FE_BUILTIN_INFL:
	case FE_BUILTIN_HUGE_VALL:
		node = float_special(ctx, call, FE_FCT_LONG_DOUBLE, 0);
		break;

	case FE_BUILTIN_NANF:
		node = float_special(ctx, call, FE_FCT_FLOAT, 1);
		break;

	case FE_BUILTIN_NAN:
		node = float_special(ctx, call, FE_FCT_DOUBLE, 1);
		break;

	case FE_BUILTIN_NANL:
		node = float_special(ctx, call, FE_FCT_LONG_DOUBLE, 1);
		break;

	case FE_BUILTIN_NANSF:
		node = float_special(ctx, call, FE_FCT_FLOAT, 2);
		break;

	case FE_BUILTIN_NANS:
		node = float_special(ctx, call, FE_FCT_DOUBLE, 2);
		break;

	case FE_BUILTIN_NANSL:
		node = float_special(ctx, call, FE_FCT_LONG_DOUBLE, 2);
		break;

	case FE_BUILTIN_ALLOCA:
		node = builtin_alloca(ctx, call);
		break;

	case FE_BUILTIN_ALLOCA_WITH_ALIGN:
		node = builtin_alloca_with_align(ctx, call);
		break;

	case FE_BUILTIN_LAUNDER:
		node = builtin_launder(ctx, call);
		break;

	case FE_BUILTIN_COMPLEX:
		node = builtin_complex(ctx, call);
		break;

	case FE_BUILTIN_CONSTANT_P:
		node = builtin_constant_p(ctx, call);
		break;

	case FE_BUILTIN_UNREACHABLE:
	case FE_BUILTIN_TRAP:
	case FE_BUILTIN_DEBUGTRAP:
		node = builtin_unreachable(ctx, call);
		break;

	case FE_BUILTIN_IA32_PAUSE:
		node = builtin_ia32_pause(ctx, call);
		break;

	case FE_BUILTIN_FLT_ROUNDS:
		node = builtin_flt_rounds(ctx, call);
		break;

	case FE_BUILTIN_EXPECT_PROBABILITY:
		node = builtin_expect_probability(ctx, call);
		break;

	case FE_BUILTIN_ASSUME_ALIGNED:
	case FE_BUILTIN_EXTRACT_RETURN_ADDR:
	case FE_BUILTIN_FROB_RETURN_ADDR:
		node = builtin_assume_aligned(ctx, call);
		break;

	case FE_BUILTIN_ASSUME:
		node = builtin_assume(ctx, call);
		break;

	case FE_BUILTIN_PREFETCH:
		node = builtin_prefetch(ctx, call);
		break;

	case FE_BUILTIN_OBJECT_SIZE:
	case FE_BUILTIN_DYNAMIC_OBJECT_SIZE:
		node = builtin_object_size(ctx, call);
		break;

	case FE_BUILTIN_CPU_INIT:
	case FE_BUILTIN_CPU_SUPPORTS:
	case FE_BUILTIN_CPU_IS:
		node = builtin_cpu(ctx, call);
		break;

	case FE_BUILTIN_FRAME_ADDRESS:
	case FE_BUILTIN_RETURN_ADDRESS:
		node = builtin_frame_address(ctx, call);
		break;

	case FE_BUILTIN_UNWIND_INIT:
		node = builtin_unwind_init(ctx, call);
		break;

	case FE_BUILTIN_CLEAR_CACHE:
		node = builtin_clear_cache(ctx, call);
		break;

	case FE_BUILTIN_ADD_OVERFLOW:
	case FE_BUILTIN_SUB_OVERFLOW:
	case FE_BUILTIN_MUL_OVERFLOW:
		node = builtin_overflow(ctx, call);
		break;

	case FE_BUILTIN_TYPED_OVERFLOW:
		node = builtin_typed_overflow(ctx, call);
		break;

	case FE_BUILTIN_ADD_OVERFLOW_P:
	case FE_BUILTIN_SUB_OVERFLOW_P:
	case FE_BUILTIN_MUL_OVERFLOW_P:
		node = builtin_overflow_p(ctx, call);
		break;

	case FE_BUILTIN_CLZ:
	case FE_BUILTIN_CLZL:
	case FE_BUILTIN_CLZLL:
	case FE_BUILTIN_CTZ:
	case FE_BUILTIN_CTZL:
	case FE_BUILTIN_CTZLL:
	case FE_BUILTIN_POPCOUNT:
	case FE_BUILTIN_POPCOUNTL:
	case FE_BUILTIN_POPCOUNTLL:
	case FE_BUILTIN_PARITY:
	case FE_BUILTIN_PARITYL:
	case FE_BUILTIN_PARITYLL:
	case FE_BUILTIN_FFS:
	case FE_BUILTIN_FFSL:
	case FE_BUILTIN_FFSLL:
		node = builtin_bits(ctx, call);
		break;

	case FE_BUILTIN_CLRSB:
	case FE_BUILTIN_CLRSBL:
	case FE_BUILTIN_CLRSBLL:
		node = builtin_clrsb(ctx, call);
		break;

	case FE_BUILTIN_MEMCPY:
	case FE_BUILTIN_MEMMOVE:
	case FE_BUILTIN_MEMSET:
	case FE_BUILTIN_MEMCMP:
	case FE_BUILTIN_MEMCHR:
	case FE_BUILTIN_STRLEN:
	case FE_BUILTIN_STRCMP:
	case FE_BUILTIN_STRNCMP:
	case FE_BUILTIN_STRCPY:
	case FE_BUILTIN_STRNCPY:
	case FE_BUILTIN_STRCAT:
	case FE_BUILTIN_STRNCAT:
	case FE_BUILTIN_STRCHR:
	case FE_BUILTIN_STRRCHR:
	case FE_BUILTIN_STRSTR:
	case FE_BUILTIN_STRSPN:
	case FE_BUILTIN_STRCSPN:
	case FE_BUILTIN_STRPBRK:
	case FE_BUILTIN_MALLOC:
	case FE_BUILTIN_CALLOC:
	case FE_BUILTIN_REALLOC:
	case FE_BUILTIN_FREE:
	case FE_BUILTIN_ABORT:
	case FE_BUILTIN_EXIT:
	case FE_BUILTIN__EXIT:
	case FE_BUILTIN_ABS:
	case FE_BUILTIN_LABS:
	case FE_BUILTIN_LLABS:
	case FE_BUILTIN_PRINTF:
	case FE_BUILTIN_FPRINTF:
	case FE_BUILTIN_SPRINTF:
	case FE_BUILTIN_SNPRINTF:
	case FE_BUILTIN_VSNPRINTF:
	case FE_BUILTIN_PUTS:
	case FE_BUILTIN_PUTCHAR:
	case FE_BUILTIN_STRDUP:
	case FE_BUILTIN_STRNDUP:
		node = builtin_library(ctx, call);
		break;

	case FE_BUILTIN_LIBM:
		node = builtin_libm(ctx, call);
		break;

	case FE_BUILTIN_ISNAN:
	case FE_BUILTIN_ISINF:
	case FE_BUILTIN_ISFINITE:
	case FE_BUILTIN_ISNORMAL:
	case FE_BUILTIN_SIGNBIT:
	case FE_BUILTIN_SIGNBITF:
	case FE_BUILTIN_SIGNBITL:
	case FE_BUILTIN_ISINF_SIGN:
	case FE_BUILTIN_FPCLASSIFY:
	case FE_BUILTIN_ISGREATER:
	case FE_BUILTIN_ISGREATEREQUAL:
	case FE_BUILTIN_ISLESS:
	case FE_BUILTIN_ISLESSEQUAL:
	case FE_BUILTIN_ISLESSGREATER:
	case FE_BUILTIN_ISUNORDERED:
	case FE_BUILTIN_FABS:
	case FE_BUILTIN_FABSF:
	case FE_BUILTIN_FABSL:
	case FE_BUILTIN_COPYSIGN:
	case FE_BUILTIN_COPYSIGNF:
	case FE_BUILTIN_COPYSIGNL:
		node = builtin_classify(ctx, call);
		break;

	case FE_BUILTIN_ATOMIC_LOAD:
	case FE_BUILTIN_ATOMIC_STORE:
	case FE_BUILTIN_ATOMIC_EXCHANGE:
	case FE_BUILTIN_ATOMIC_CMPXCHG_STRONG:
	case FE_BUILTIN_ATOMIC_CMPXCHG_WEAK:
	case FE_BUILTIN_ATOMIC_FETCH_ADD:
	case FE_BUILTIN_ATOMIC_FETCH_SUB:
	case FE_BUILTIN_ATOMIC_FETCH_AND:
	case FE_BUILTIN_ATOMIC_FETCH_OR:
	case FE_BUILTIN_ATOMIC_FETCH_XOR:
	case FE_BUILTIN_ATOMIC_THREAD_FENCE:
	case FE_BUILTIN_ATOMIC_SIGNAL_FENCE:
	case FE_BUILTIN_ATOMIC_IS_LOCK_FREE:
	case FE_BUILTIN_ATOMIC_ADD_FETCH:
	case FE_BUILTIN_ATOMIC_SUB_FETCH:
	case FE_BUILTIN_ATOMIC_AND_FETCH:
	case FE_BUILTIN_ATOMIC_OR_FETCH:
	case FE_BUILTIN_ATOMIC_XOR_FETCH:
	case FE_BUILTIN_ATOMIC_CMPXCHG_N:
	case FE_BUILTIN_ATOMIC_FETCH_NAND:
	case FE_BUILTIN_ATOMIC_NAND_FETCH:
		node = builtin_atomic(ctx, call);
		break;

	case FE_BUILTIN_ATOMIC_LOAD_TO:
	case FE_BUILTIN_ATOMIC_STORE_FROM:
	case FE_BUILTIN_ATOMIC_EXCHANGE_TO:
	case FE_BUILTIN_ATOMIC_CMPXCHG_FROM:
		node = builtin_atomic_memory(ctx, call);
		break;

	case FE_BUILTIN_ATOMIC_TEST_AND_SET:
	case FE_BUILTIN_ATOMIC_CLEAR:
		node = builtin_atomic_flag(ctx, call);
		break;

	default:
		node = builtin_expect(ctx, call);
		break;
	}

	/* Succeeded: the typed node, or the stand-in of a reported mistake. */
	return node;
}

/*
 * Generates the IR of a builtin call that is typed but not folded.
 *
 * The byte swaps are shifted and masked into place, alloca allocates stack,
 * and expect gives the value of its first argument.
 */
int
fe_builtin_irgen(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value argument;
	struct fe_value discarded;
	struct ir_block *block;
	ir_vreg result;
	unsigned index;
	int status;

	/* Chooses by the builtin. */
	switch (call->builtin) {
	case FE_BUILTIN_BSWAP16:
		status = irgen_bswap(gen, call, 2, value);
		break;

	case FE_BUILTIN_BSWAP32:
		status = irgen_bswap(gen, call, 4, value);
		break;

	case FE_BUILTIN_BSWAP64:
		status = irgen_bswap(gen, call, 8, value);
		break;

	case FE_BUILTIN_ROTATELEFT8:
		status = irgen_rotate(gen, call, 8, 1, value);
		break;

	case FE_BUILTIN_ROTATELEFT16:
		status = irgen_rotate(gen, call, 16, 1, value);
		break;

	case FE_BUILTIN_ROTATELEFT32:
		status = irgen_rotate(gen, call, 32, 1, value);
		break;

	case FE_BUILTIN_ROTATELEFT64:
		status = irgen_rotate(gen, call, 64, 1, value);
		break;

	case FE_BUILTIN_ROTATERIGHT8:
		status = irgen_rotate(gen, call, 8, 0, value);
		break;

	case FE_BUILTIN_ROTATERIGHT16:
		status = irgen_rotate(gen, call, 16, 0, value);
		break;

	case FE_BUILTIN_ROTATERIGHT32:
		status = irgen_rotate(gen, call, 32, 0, value);
		break;

	case FE_BUILTIN_ROTATERIGHT64:
		status = irgen_rotate(gen, call, 64, 0, value);
		break;

	case FE_BUILTIN_BITREVERSE8:
		status = irgen_bitreverse(gen, call, 8, value);
		break;

	case FE_BUILTIN_BITREVERSE16:
		status = irgen_bitreverse(gen, call, 16, value);
		break;

	case FE_BUILTIN_BITREVERSE32:
		status = irgen_bitreverse(gen, call, 32, value);
		break;

	case FE_BUILTIN_BITREVERSE64:
		status = irgen_bitreverse(gen, call, 64, value);
		break;

	case FE_BUILTIN_ALLOCA:
		/* The size is a register or a constant; the memory lives to the end of the function. */
		status = fe_irgen_rvalue(gen, call->args[0], &argument);
		if (status != 0)
			return -1;

		if (gen->builder.block == NULL) {
			block = ir_block_new(gen->func);
			ir_builder_set_block(&gen->builder, block);
		}

		result = ir_emit_alloca(&gen->builder, argument.operand, 16);
		memset(value, 0, sizeof(*value));
		value->kind = FE_VALUE_SCALAR;
		value->type = ir_pointer_type(gen->module);
		value->operand = ir_opd_vreg(result);
		status = 0;
		break;

	case FE_BUILTIN_ALLOCA_WITH_ALIGN:
		status = irgen_alloca_with_align(gen, call, value);
		break;

	case FE_BUILTIN_LAUNDER:
		status = fe_irgen_rvalue(gen, call->args[0], value);
		break;

	case FE_BUILTIN_EXPECT:
		/* The expectation is only a hint; the value is the first argument. */
		status = fe_irgen_rvalue(gen, call->args[0], value);
		if (status != 0)
			return -1;

		status = fe_irgen_rvalue(gen, call->args[1], &discarded);
		break;

	case FE_BUILTIN_ASSUME_ALIGNED:
	case FE_BUILTIN_EXTRACT_RETURN_ADDR:
	case FE_BUILTIN_FROB_RETURN_ADDR:
		/* The alignment is only a promise; the value is the pointer, and the other arguments are evaluated for their effects. */
		status = fe_irgen_rvalue(gen, call->args[0], value);
		if (status != 0)
			return -1;

		for (index = 1; index < call->arg_count; index++) {
			status = fe_irgen_rvalue(gen, call->args[index], &discarded);
			if (status != 0)
				return -1;
		}

		status = 0;
		break;

	case FE_BUILTIN_PREFETCH:
		/* The address is evaluated for its effects and the hint is dropped. */
		status = fe_irgen_rvalue(gen, call->args[0], &discarded);
		if (status != 0)
			return -1;

		memset(value, 0, sizeof(*value));
		value->kind = FE_VALUE_NONE;
		value->type = IR_VOID;
		status = 0;
		break;

	case FE_BUILTIN_ASSUME:
	case FE_BUILTIN_CPU_INIT:
		/* No code: the operand of assume is not evaluated, and the cpu has nothing to be told. */
		memset(value, 0, sizeof(*value));
		value->kind = FE_VALUE_NONE;
		value->type = IR_VOID;
		status = 0;
		break;

	case FE_BUILTIN_COMPLEX:
		/* The two parts are stored into a temporary that holds the complex value. */
		status = irgen_complex(gen, call, value);
		break;

	case FE_BUILTIN_FRAME_ADDRESS:
		/* The frame pointer of the function is read. */
		status = irgen_frame_address(gen, value);
		break;

	case FE_BUILTIN_RETURN_ADDRESS:
		/* The address the function returns to is read. */
		status = irgen_return_address(gen, value);
		break;

	case FE_BUILTIN_UNWIND_INIT:
		/* No instruction: the back end saves every callee-saved register in the prologue. */
		gen->func->saves_all_callee_saved = 1;
		memset(value, 0, sizeof(*value));
		value->kind = FE_VALUE_NONE;
		value->type = IR_VOID;
		status = 0;
		break;

	case FE_BUILTIN_CLEAR_CACHE:
		/* The range of code is made visible to instruction fetch, by the library where the caches need it. */
		status = irgen_clear_cache(gen, call, value);
		break;

	case FE_BUILTIN_ADD_OVERFLOW:
	case FE_BUILTIN_SUB_OVERFLOW:
	case FE_BUILTIN_MUL_OVERFLOW:
	case FE_BUILTIN_ADD_OVERFLOW_P:
	case FE_BUILTIN_SUB_OVERFLOW_P:
	case FE_BUILTIN_MUL_OVERFLOW_P:
		/* The result and whether it overflowed are computed on 64-bit numbers. */
		status = irgen_overflow(gen, call, value);
		break;

	case FE_BUILTIN_CLZ:
	case FE_BUILTIN_CLZL:
	case FE_BUILTIN_CLZLL:
	case FE_BUILTIN_CTZ:
	case FE_BUILTIN_CTZL:
	case FE_BUILTIN_CTZLL:
	case FE_BUILTIN_POPCOUNT:
	case FE_BUILTIN_POPCOUNTL:
	case FE_BUILTIN_POPCOUNTLL:
	case FE_BUILTIN_PARITY:
	case FE_BUILTIN_PARITYL:
	case FE_BUILTIN_PARITYLL:
	case FE_BUILTIN_FFS:
	case FE_BUILTIN_FFSL:
	case FE_BUILTIN_FFSLL:
		/* The count is made of shifts, masks and sums, which every target has. */
		status = irgen_bits(gen, call, value);
		break;

	case FE_BUILTIN_CLRSB:
	case FE_BUILTIN_CLRSBL:
	case FE_BUILTIN_CLRSBLL:
		/* Count leading redundant sign bits via XOR with the sign mask and clz. */
		status = irgen_clrsb(gen, call, value);
		break;

	case FE_BUILTIN_MEMCPY:
	case FE_BUILTIN_MEMMOVE:
	case FE_BUILTIN_MEMSET:
	case FE_BUILTIN_MEMCMP:
	case FE_BUILTIN_MEMCHR:
	case FE_BUILTIN_STRLEN:
	case FE_BUILTIN_STRCMP:
	case FE_BUILTIN_STRNCMP:
	case FE_BUILTIN_STRCPY:
	case FE_BUILTIN_STRNCPY:
	case FE_BUILTIN_STRCAT:
	case FE_BUILTIN_STRNCAT:
	case FE_BUILTIN_STRCHR:
	case FE_BUILTIN_STRRCHR:
	case FE_BUILTIN_STRSTR:
	case FE_BUILTIN_STRSPN:
	case FE_BUILTIN_STRCSPN:
	case FE_BUILTIN_STRPBRK:
	case FE_BUILTIN_MALLOC:
	case FE_BUILTIN_CALLOC:
	case FE_BUILTIN_REALLOC:
	case FE_BUILTIN_FREE:
	case FE_BUILTIN_ABORT:
	case FE_BUILTIN_EXIT:
	case FE_BUILTIN__EXIT:
	case FE_BUILTIN_ABS:
	case FE_BUILTIN_LABS:
	case FE_BUILTIN_LLABS:
	case FE_BUILTIN_PRINTF:
	case FE_BUILTIN_FPRINTF:
	case FE_BUILTIN_SPRINTF:
	case FE_BUILTIN_SNPRINTF:
	case FE_BUILTIN_VSNPRINTF:
	case FE_BUILTIN_PUTS:
	case FE_BUILTIN_PUTCHAR:
	case FE_BUILTIN_STRDUP:
	case FE_BUILTIN_STRNDUP:
		/* The function of the library is called, or a block is copied or filled. */
		status = irgen_library(gen, call, value);
		break;

	case FE_BUILTIN_LIBM:
		/* The function of <math.h> of the same name is called. */
		status = irgen_libm(gen, call, value);
		break;

	case FE_BUILTIN_ISNAN:
	case FE_BUILTIN_ISINF:
	case FE_BUILTIN_ISFINITE:
	case FE_BUILTIN_ISNORMAL:
	case FE_BUILTIN_SIGNBIT:
	case FE_BUILTIN_SIGNBITF:
	case FE_BUILTIN_SIGNBITL:
	case FE_BUILTIN_ISINF_SIGN:
	case FE_BUILTIN_FPCLASSIFY:
	case FE_BUILTIN_ISGREATER:
	case FE_BUILTIN_ISGREATEREQUAL:
	case FE_BUILTIN_ISLESS:
	case FE_BUILTIN_ISLESSEQUAL:
	case FE_BUILTIN_ISLESSGREATER:
	case FE_BUILTIN_ISUNORDERED:
	case FE_BUILTIN_FABS:
	case FE_BUILTIN_FABSF:
	case FE_BUILTIN_FABSL:
	case FE_BUILTIN_COPYSIGN:
	case FE_BUILTIN_COPYSIGNF:
	case FE_BUILTIN_COPYSIGNL:
		/* The value is computed by comparisons and by reading and writing the sign byte, with no call. */
		status = irgen_classify(gen, call, value);
		break;

	case FE_BUILTIN_UNREACHABLE:
		/* The point is marked as one that control never reaches, which closes the block. */
		if (gen->builder.block == NULL) {
			block = ir_block_new(gen->func);
			ir_builder_set_block(&gen->builder, block);
		}

		ir_emit_unreachable(&gen->builder);
		status = 0;
		break;

	case FE_BUILTIN_TRAP:
		/* The same, with the trapping instruction of the target before the end of the block. */
		if (gen->builder.block == NULL) {
			block = ir_block_new(gen->func);
			ir_builder_set_block(&gen->builder, block);
		}

		ir_emit_trap(&gen->builder);
		status = 0;
		break;

	case FE_BUILTIN_DEBUGTRAP:
		status = irgen_debugtrap(gen, value);
		break;

	case FE_BUILTIN_IA32_PAUSE:
		status = irgen_ia32_pause(gen, value);
		break;

	case FE_BUILTIN_FLT_ROUNDS:
		status = irgen_flt_rounds(gen, value);
		break;

	case FE_BUILTIN_ATOMIC_LOAD:
	case FE_BUILTIN_ATOMIC_STORE:
	case FE_BUILTIN_ATOMIC_EXCHANGE:
	case FE_BUILTIN_ATOMIC_CMPXCHG_STRONG:
	case FE_BUILTIN_ATOMIC_CMPXCHG_WEAK:
	case FE_BUILTIN_ATOMIC_FETCH_ADD:
	case FE_BUILTIN_ATOMIC_FETCH_SUB:
	case FE_BUILTIN_ATOMIC_FETCH_AND:
	case FE_BUILTIN_ATOMIC_FETCH_OR:
	case FE_BUILTIN_ATOMIC_FETCH_XOR:
	case FE_BUILTIN_ATOMIC_THREAD_FENCE:
	case FE_BUILTIN_ATOMIC_SIGNAL_FENCE:
	case FE_BUILTIN_ATOMIC_ADD_FETCH:
	case FE_BUILTIN_ATOMIC_SUB_FETCH:
	case FE_BUILTIN_ATOMIC_AND_FETCH:
	case FE_BUILTIN_ATOMIC_OR_FETCH:
	case FE_BUILTIN_ATOMIC_XOR_FETCH:
	case FE_BUILTIN_ATOMIC_FETCH_NAND:
	case FE_BUILTIN_ATOMIC_NAND_FETCH:
	case FE_BUILTIN_ATOMIC_LOAD_TO:
	case FE_BUILTIN_ATOMIC_STORE_FROM:
	case FE_BUILTIN_ATOMIC_EXCHANGE_TO:
	case FE_BUILTIN_ATOMIC_CMPXCHG_FROM:
	case FE_BUILTIN_ATOMIC_TEST_AND_SET:
	case FE_BUILTIN_SYNC_BOOL_CAS:
	case FE_BUILTIN_SYNC_VAL_CAS:
		/* Each is an atomic instruction, or a call of the library for a size without one. */
		status = irgen_atomic(gen, call, value);
		break;

	default:
		/* The typing folds the infinities and NaNs, and is_lock_free folds to a constant. */
		zc_internal_error(__FILE__, __LINE__, "a builtin the code generator does not know");
		status = -1;
		break;
	}

	/* Reports whether the builtin was generated. */
	if (status != 0)
		return -1;

	/* Succeeded: the value of the builtin. */
	return 0;
}

/*
 * Strips one leading and one trailing "__" from a name, so that __packed__ and packed are the same attribute.
 *
 * The result is interned, and so lives as long as the preprocessor.
 */
static const char *
attribute_base_name(
	struct fe_ctx *ctx,
	const char *spelling,
	size_t length)
{
	const char *base;
	int has_prefix;
	int has_suffix;

	/* A name that is too short to hold both underscore pairs and a letter is kept as it is. */
	if (length <= 4)
		return spelling;

	/* Looks for the underscore pair at the start of the name. */
	has_prefix = 0;
	if (spelling[0] == '_' && spelling[1] == '_')
		has_prefix = 1;

	/* Looks for the underscore pair at the end of the name. */
	has_suffix = 0;
	if (spelling[length - 1] == '_' && spelling[length - 2] == '_')
		has_suffix = 1;

	/* Both ends must carry the pair. */
	if (has_prefix == 0 || has_suffix == 0)
		return spelling;

	/* Interns the inside, which the table is searched with. */
	base = pp_intern(ctx->pp, spelling + 2, length - 4);

	/* Succeeded: the name without the underscores. */
	return base;
}

/*
 * Checks whether an unsupported attribute has a harmless no-op argument.
 *
 * Returns 1 when the argument is a harmless no-op (and its parentheses were
 * consumed), -1 when parentheses were consumed but the argument is not a
 * no-op, and 0 when no parentheses were consumed.
 */
int
fe_builtin_attribute_is_harmless_noop(
	struct fe_ctx *ctx,
	const char *name)
{
	struct fe_expr *expr;
	struct fe_const constant;
	const struct fe_token *token;
	const char *base;
	const char *text;
	size_t text_len;
	int is_pfe;
	int is_as;
	int is_strub;
	int is_sso;
	int is_tv;
	int status;
	int matched;

	base = attribute_base_name(ctx, name, strlen(name));
	is_pfe = (strcmp(base, "patchable_function_entry") == 0);
	is_as = (strcmp(base, "address_space") == 0);
	is_strub = (strcmp(base, "strub") == 0);
	is_sso = (strcmp(base, "scalar_storage_order") == 0);
	is_tv = (strcmp(base, "target_version") == 0);
	if (is_pfe == 0 && is_as == 0 && is_strub == 0 && is_sso == 0 && is_tv == 0)
		return 0;

	/* Without an argument list there is no harmless value to inspect. */
	if (is_punct_next(ctx, FE_P_LPAREN) == 0)
		return 0;

	fe_advance(&ctx->lexer);

	/* Integer-argument no-ops: patchable_function_entry(0[, 0]) and address_space(0). */
	if (is_pfe != 0 || is_as != 0) {
		expr = fe_parse_assignment(ctx);
		matched = 0;
		if (ctx->options->syntax_only != 0) {
			if (expr->kind == FE_E_INT && expr->int_value == 0)
				matched = 1;
		} else {
			expr = fe_sema_full_expr(ctx, expr);
			status = fe_const_eval(ctx, expr, FE_CONST_INTEGRAL, &constant);
			if (status == 1 && constant.kind == FE_CONST_INT &&
			    constant.bits == 0 && constant.bits_high == 0)
				matched = 1;
		}

		if (matched != 0) {
			if (is_punct_next(ctx, FE_P_RPAREN) != 0) {
				fe_advance(&ctx->lexer);
				return 1;
			}

			if (is_pfe != 0 && is_punct_next(ctx, FE_P_COMMA) != 0) {
				fe_advance(&ctx->lexer);
				expr = fe_parse_assignment(ctx);
				matched = 0;
				if (ctx->options->syntax_only != 0) {
					if (expr->kind == FE_E_INT && expr->int_value == 0)
						matched = 1;
				} else {
					expr = fe_sema_full_expr(ctx, expr);
					status = fe_const_eval(ctx, expr, FE_CONST_INTEGRAL, &constant);
					if (status == 1 && constant.kind == FE_CONST_INT &&
					    constant.bits == 0 && constant.bits_high == 0)
						matched = 1;
				}

				if (matched != 0 && is_punct_next(ctx, FE_P_RPAREN) != 0) {
					fe_advance(&ctx->lexer);
					return 1;
				}
			}
		}

		skip_balanced(ctx, 1);
		return -1;
	}

	/* String-argument no-ops: strub, scalar_storage_order, and target_version. */
	token = fe_peek(&ctx->lexer, 0);
	matched = 0;
	if (token->kind == FE_T_STRING && token->element_size == 1 && token->element_count > 0) {
		text = (const char *)token->bytes;
		text_len = token->element_count - 1;
		if (is_strub != 0) {
			if ((text_len == 8 && memcmp(text, "disabled", 8) == 0) ||
			    (text_len == 8 && memcmp(text, "callable", 8) == 0))
				matched = 1;
		} else if (is_tv != 0) {
			if (text_len == 7 && memcmp(text, "default", 7) == 0)
				matched = 1;
		} else if (is_sso != 0) {
			if (ctx->target->big_endian == 0 && text_len == 13 && memcmp(text, "little-endian", 13) == 0)
				matched = 1;
			else if (ctx->target->big_endian != 0 && text_len == 10 && memcmp(text, "big-endian", 10) == 0)
				matched = 1;
		}
	}

	if (matched != 0) {
		fe_advance(&ctx->lexer);
		if (is_punct_next(ctx, FE_P_RPAREN) != 0) {
			fe_advance(&ctx->lexer);
			return 1;
		}
	}

	skip_balanced(ctx, 1);
	return -1;
}

/*
 * Finds an attribute the compiler does not carry out by its name without
 * underscores and the way it is spelled (SPELLED_*); NULL when it is not one.
 */
static const struct unsupported_attribute *
find_unsupported_attribute(
	const char *name,
	unsigned spelling)
{
	size_t count;
	size_t index;
	int different;

	/* Compares the name with each entry that may be spelled so. */
	count = sizeof(unsupported_attribute_table) / sizeof(unsupported_attribute_table[0]);
	for (index = 0; index < count; index++) {
		if ((unsupported_attribute_table[index].spellings & spelling) == 0)
			continue;

		different = strcmp(name, unsupported_attribute_table[index].name);
		if (different == 0)
			return &unsupported_attribute_table[index];
	}

	/* The name is not in the table. */
	return NULL;
}

/*
 * Reads one __attribute__((...)) list: 0, or -1 when its punctuation is broken.
 *
 * The caller found the keyword.  A broken list is skipped to its closing
 * parentheses so the declaration around it can still be read.
 */
static int
parse_attribute_list(
	struct fe_ctx *ctx,
	struct fe_attrs *attrs)
{
	const struct fe_token *token;
	int accepted;
	int status;

	/* Takes the keyword. */
	fe_advance(&ctx->lexer);

	/* The list is written inside two pairs of parentheses. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "__attribute__");
	if (accepted == 0)
		return -1;

	accepted = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "__attribute__(");
	if (accepted == 0) {
		skip_balanced(ctx, 1);
		return -1;
	}

	/* Reads the attributes, which are separated by commas. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			break;

		/* An empty position between commas, or after the last one, is read over. */
		if (token->kind == FE_T_PUNCT && token->punct == FE_P_COMMA) {
			fe_advance(&ctx->lexer);
			continue;
		}

		/* The first closing parenthesis ends the attributes. */
		if (token->kind == FE_T_PUNCT && token->punct == FE_P_RPAREN)
			break;

		/* One attribute, with its arguments. */
		status = parse_one_attribute(ctx, attrs);
		if (status != 0) {
			skip_balanced(ctx, 2);
			return -1;
		}
	}

	/* The two closing parentheses end the list. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the attribute list");
	if (accepted == 0)
		return -1;

	accepted = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the attribute list)");
	if (accepted == 0)
		return -1;

	/* Succeeded: the list is read. */
	return 0;
}

/*
 * Reads one attribute of an __attribute__ list and adds it to attrs: 0, or -1 when no name follows.
 *
 * A wrong argument is reported and the attribute is dropped; the stream is
 * left after the attribute's arguments in every case that returns 0.
 */
static int
parse_one_attribute(
	struct fe_ctx *ctx,
	struct fe_attrs *attrs)
{
	const struct fe_token *token;
	struct zc_loc loc;
	const char *name;
	size_t length;
	int status;

	/* An attribute starts with its name, which is a word even when it is also a keyword (const). */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_IDENT && token->kind != FE_T_KEYWORD) {
		zc_error(ctx->diag, &token->loc, "expected an attribute name");
		return -1;
	}

	loc = token->loc;
	name = token->spelling;
	length = token->length;
	fe_advance(&ctx->lexer);

	/* The meaning of the name and its arguments are the same in the standard syntax. */
	status = fe_builtin_parse_named_attribute(ctx, &loc, name, length, NULL, attrs);
	if (status < 0)
		return -1;

	/* Succeeded: the attribute is read. */
	return 0;
}

/*
 * Reads the arguments of the attribute whose name was read and adds it to attrs: 1, or 0 when it has no effect.
 *
 * The name may have the underscores of the __name__ form.  An unknown name
 * warns, a name the program would not mean the same without is an error, a
 * wrong argument is reported and the attribute is dropped, and the stream is
 * left after the arguments.  [[gnu::name]] comes here too.
 */
int
fe_builtin_parse_named_attribute(
	struct fe_ctx *ctx,
	const struct zc_loc *loc_in,
	const char *spelling,
	size_t length,
	const char *shown,
	struct fe_attrs *attrs)
{
	const struct attribute_entry *entry;
	const struct unsupported_attribute *unsupported;
	struct zc_loc loc;
	const char *name;
	size_t count;
	size_t index;
	int different;
	int noop;
	int bare;

	loc = *loc_in;
	name = attribute_base_name(ctx, spelling, length);

	/* Looks the name up in the table. */
	entry = NULL;
	count = sizeof(attribute_table) / sizeof(attribute_table[0]);
	for (index = 0; index < count; index++) {
		different = strcmp(name, attribute_table[index].name);
		if (different == 0) {
			entry = &attribute_table[index];
			break;
		}
	}

	/* The diagnostics give the name as it was written with its prefix, when it had one. */
	if (shown == NULL)
		shown = name;

	/* A name of another compiler is reported and its arguments are read past. */
	if (entry == NULL) {
		unsupported = find_unsupported_attribute(name, SPELLED_GNU);
		if (unsupported == NULL) {
			/* Nothing is known to depend on it. */
			zc_warning(ctx->diag, &loc, "unknown attribute '%s' ignored", shown);
			skip_attribute_arguments(ctx);
		} else if ((unsupported->targets & (1U << ctx->target->arch)) == 0) {
			/* It belongs to another processor and changes nothing here. */
			zc_warning(ctx->diag, &loc, "'%s' attribute is ignored on this target", shown);
			skip_attribute_arguments(ctx);
		} else {
			/* Harmless no-op arguments of selected attributes are silently accepted. */
			noop = fe_builtin_attribute_is_harmless_noop(ctx, name);
			if (noop == 1)
				return 0;

			/* The program would not mean what it says without it. */
			zc_error(ctx->diag, &loc, "attribute '%s' is not supported", shown);
			if (noop == 0)
				skip_attribute_arguments(ctx);
		}

		return 0;
	}

	/* Applies the attribute by what it means. */
	switch (entry->kind) {
	case ATTRIBUTE_PACKED:
		attrs->packed = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_ALIGNED:
		apply_aligned(ctx, &loc, name, attrs);
		break;

	case ATTRIBUTE_WEAK:
		attrs->weak = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_VISIBILITY:
		apply_visibility(ctx, &loc, name, attrs);
		break;

	case ATTRIBUTE_SECTION:
		apply_section(ctx, &loc, name, attrs);
		break;

	case ATTRIBUTE_PERSISTENT:
		bare = attribute_no_arguments(ctx, &loc, shown);
		if (bare == 0)
			return 0;

		/* The declaration decides later whether it has an effect; only the order against section is known here. */
		attrs->persistent = 1;
		if (attrs->section != NULL)
			attrs->persistent_after_section = 1;

		break;

	case ATTRIBUTE_RETAIN:
		bare = attribute_no_arguments(ctx, &loc, shown);
		if (bare == 0)
			return 0;

		attrs->retain = 1;
		attrs->used = 1;
		break;

	case ATTRIBUTE_ALIAS:
		apply_alias(ctx, &loc, name, attrs);
		break;

	case ATTRIBUTE_USED:
		attrs->used = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_NOINLINE:
		attrs->noinline = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_ALWAYS_INLINE:
		attrs->always_inline = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_RETURNS_TWICE:
		attrs->returns_twice = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_GNU_INLINE:
		attrs->gnu_inline = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_MS_ABI:
		apply_call_conv(ctx, &loc, "ms_abi", FE_CC_MS, attrs);
		break;

	case ATTRIBUTE_SYSV_ABI:
		apply_call_conv(ctx, &loc, "sysv_abi", FE_CC_SYSV, attrs);
		break;

	case ATTRIBUTE_REGPARM:
		apply_regparm(ctx, &loc, name, attrs);
		break;

	case ATTRIBUTE_NORETURN:
		attrs->noreturn = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_UNUSED:
		attrs->maybe_unused = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_DEPRECATED:
		apply_deprecated(ctx, name, attrs);
		break;

	case ATTRIBUTE_CONSTRUCTOR:
		attrs->constructor = 1;
		apply_priority(ctx, &loc, name, &attrs->has_constructor_priority, &attrs->constructor_priority);
		break;

	case ATTRIBUTE_DESTRUCTOR:
		attrs->destructor = 1;
		apply_priority(ctx, &loc, name, &attrs->has_destructor_priority, &attrs->destructor_priority);
		break;

	case ATTRIBUTE_FALLTHROUGH:
		/* Only a statement made of attributes reads this; anywhere else it has no effect. */
		attrs->fallthrough = 1;
		skip_attribute_arguments(ctx);
		return 0;

	case ATTRIBUTE_ASSUME:
		apply_assume(ctx, &loc, shown, attrs);
		break;

	case ATTRIBUTE_TARGET:
		/* What it asks for is judged with the attributes next to it. */
		apply_target(ctx, &loc, shown, attrs);
		return 0;

	default:
		/* The code does not depend on the attribute. */
		skip_attribute_arguments(ctx);
		return 0;
	}

	/* Succeeded: the attribute is read and recorded. */
	return 1;
}

/*
 * Reads aligned or aligned(n) and raises attrs->aligned.
 *
 * Without an argument the alignment is the largest one the target uses for
 * any type.  The argument is a power of two.
 */
static void
apply_aligned(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	struct fe_attrs *attrs)
{
	uint64_t value;
	int has_argument;
	int status;

	/* Without an argument the strictest alignment of the target is meant. */
	has_argument = is_punct_next(ctx, FE_P_LPAREN);
	if (has_argument == 0) {
		/* The strictest alignment only raises what the object has. */
		if (ctx->target->max_align > attrs->aligned)
			attrs->aligned = ctx->target->max_align;

		return;
	}

	/* Reads the alignment, which is an integer constant. */
	status = attribute_int_argument(ctx, name, &value);
	if (status != 0)
		return;

	/* Only a power of two names an alignment. */
	if (value == 0 || (value & (value - 1)) != 0) {
		zc_error(ctx->diag, loc, "requested alignment is not a power of 2");
		return;
	}

	/* The alignment is kept in an unsigned field, and nothing needs one near its limit. */
	if (value > 268435456U) {
		zc_error(ctx->diag, loc, "requested alignment is too large");
		return;
	}

	/* The larger request wins when the attribute is written twice. */
	if (value > attrs->aligned)
		attrs->aligned = (unsigned)value;
}

/*
 * Records ms_abi or sysv_abi in attrs: the attribute takes no argument.
 *
 * The two conventions are those of an x86_64 target; the other targets warn
 * and read past the attribute, as the compilers that have no such convention
 * do.  Naming both conventions in one list is an error.
 *
 * Values referenced: [Microsoft x64 calling convention] the register and
 * stack placement of the arguments that FE_CC_MS selects in the back end;
 * [GCC attribute documentation] ms_abi and sysv_abi.
 */
static void
apply_call_conv(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	unsigned call_conv,
	struct fe_attrs *attrs)
{
	/* Only the x86_64 target has two conventions to choose between. */
	skip_attribute_arguments(ctx);
	if (ctx->target->arch != ZC_ARCH_X86_64) {
		zc_warning(ctx->diag, loc, "'%s' attribute is ignored on this target", name);
		return;
	}

	/* One list cannot ask for both conventions. */
	if (attrs->call_conv != FE_CC_NONE && attrs->call_conv != call_conv) {
		zc_error(ctx->diag, loc, "'ms_abi' and 'sysv_abi' attributes are not compatible");
		return;
	}

	attrs->call_conv = call_conv;
}

/*
 * Records regparm(n) in attrs: the first n integer arguments travel in eax,
 * edx and ecx.
 *
 * Only the i386 target has the convention; the other targets warn and read
 * past the attribute, whatever the number, as GCC does.  A number above 3 is
 * an error, 0 is the ordinary convention, and two different numbers in one
 * list are an error.
 *
 * Values referenced: [GCC attribute documentation] x86 function attributes,
 * regparm.
 */
static void
apply_regparm(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	struct fe_attrs *attrs)
{
	uint64_t value;
	unsigned call_conv;
	int status;

	status = attribute_int_argument(ctx, name, &value);
	if (status != 0)
		return;

	/* Another target ignores the attribute whatever the number. */
	if (ctx->target->arch != ZC_ARCH_I386) {
		zc_warning(ctx->diag, loc, "'regparm' attribute is ignored on this target");
		return;
	}

	if (value > 3) {
		zc_error(ctx->diag, loc, "'regparm' parameter must be between 0 and 3 inclusive");
		return;
	}

	if (value == 0)
		return;

	call_conv = FE_CC_REGPARM1 + (unsigned)value - 1U;
	if (attrs->call_conv != FE_CC_NONE && attrs->call_conv != call_conv) {
		zc_error(ctx->diag, loc, "conflicting 'regparm' attributes");
		return;
	}

	attrs->call_conv = call_conv;
}

/*
 * Reads the optional priority of constructor or destructor, "( constant )" from 0 to 65535, into the priority of
 * that attribute: has_priority is set and priority holds the number.  A priority from 0 to 100 gets a warning.
 */
static void
apply_priority(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	int *has_priority,
	unsigned *priority)
{
	const struct fe_token *token;
	uint64_t value;
	int has_argument;
	int status;

	/* Without an argument the function has no priority. */
	has_argument = is_punct_next(ctx, FE_P_LPAREN);
	if (has_argument == 0)
		return;

	status = attribute_int_argument(ctx, name, &value);
	if (status != 0)
		return;

	/* The priority is one of the 16-bit numbers. */
	if (value > 65535U) {
		zc_error(ctx->diag, loc, "the priority of '%s' is not between 0 and 65535", name);
		return;
	}

	/* The priorities 0 to 100 are kept for the implementation, which is warned about as GCC does (-Wprio-ctor-dtor), except in a system header. */
	if (value <= FE_INIT_PRIORITY_RESERVED) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->from_system_header == 0)
			zc_warning(ctx->diag, loc, "%s priorities from 0 to %u are reserved for the implementation", name, (unsigned)FE_INIT_PRIORITY_RESERVED);
	}

	*has_priority = 1;
	*priority = (unsigned)value;
}

/*
 * Reads visibility("...") and sets the visibility in attrs.
 */
static void
apply_visibility(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	struct fe_attrs *attrs)
{
	const char *text;
	size_t count;
	size_t index;
	int different;
	int status;

	/* Reads the string that names the visibility. */
	status = attribute_string_argument(ctx, name, &text);
	if (status != 0)
		return;

	/* Looks the string up among the four ELF visibilities. */
	count = sizeof(visibility_table) / sizeof(visibility_table[0]);
	for (index = 0; index < count; index++) {
		different = strcmp(text, visibility_table[index].name);
		if (different == 0) {
			/* The first visibility is kept; one that differs is reported where the name is declared. */
			if (attrs->has_visibility == 0)
				attrs->visibility = visibility_table[index].value;
			else if (attrs->visibility != visibility_table[index].value)
				attrs->visibility_conflict = 1;

			attrs->has_visibility = 1;
			return;
		}
	}

	/* Any other string is not a visibility. */
	zc_error(ctx->diag, loc, "unknown visibility '%s'", text);
}

/*
 * Reads section("name") and sets the section in attrs.
 */
static void
apply_section(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	struct fe_attrs *attrs)
{
	const char *text;
	int status;

	/* Reads the string that names the section. */
	status = attribute_string_argument(ctx, name, &text);
	if (status != 0)
		return;

	/* An empty name is not a section. */
	if (text[0] == '\0') {
		zc_error(ctx->diag, loc, "the section name is empty");
		return;
	}

	/* The object or function is placed in that section. */
	attrs->section = text;
}

/*
 * Reads alias("name") and sets the symbol the declaration is another name of.
 */
static void
apply_alias(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	struct fe_attrs *attrs)
{
	const char *text;
	int status;

	/* Reads the string that names the target. */
	status = attribute_string_argument(ctx, name, &text);
	if (status != 0)
		return;

	/* An empty name is no symbol. */
	if (text[0] == '\0') {
		zc_error(ctx->diag, loc, "the alias target is empty");
		return;
	}

	/* Succeeded: the declaration names the symbol of that name. */
	attrs->alias = text;
}

/*
 * Reads target("word,word", ...) into attrs.
 *
 * The strings may be inside more parentheses, as GCC takes them.  A word that
 * keeps the function out of the floating-point registers is refused when no
 * later word takes it back (fe_builtin_refuse_target), at the declaration or,
 * for a static function, only when code that is reached needs the function.
 * Every other word chooses instructions the code may use, or turns off some
 * that it never uses, and has no effect.
 *
 * Values referenced: [GCC attribute documentation] target, x86 and AArch64
 * function attributes; [Clang attribute reference] target.
 */
static void
apply_target(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	struct fe_attrs *attrs)
{
	struct fe_target target;
	int has_argument;

	/* Without an argument it asks for nothing. */
	has_argument = is_punct_next(ctx, FE_P_LPAREN);
	if (has_argument == 0)
		return;

	fe_advance(&ctx->lexer);

	/* Reads the words, and up to the parenthesis that closes the arguments. */
	memset(&target, 0, sizeof(target));
	read_target_strings(ctx, &target);

	/* They come after the ones of the attributes before. */
	target.loc = *loc;
	target.shown = name;
	fe_builtin_target_append(&attrs->target, &target);
}

/*
 * Reads the strings of a target attribute or pragma after its opening parenthesis, that parenthesis's closing one included, and returns how many there are.
 *
 * The end of a pragma line ends them too.  What is not a narrow string has no
 * word and is read past.
 */
static unsigned
read_target_strings(
	struct fe_ctx *ctx,
	struct fe_target *target)
{
	const struct fe_token *token;
	const char *text;
	unsigned depth;
	unsigned count;

	/* Walks forward, counting the parentheses it passes. */
	count = 0;
	depth = 1;
	while (depth > 0) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			break;

		/* Interns the text of a string without its terminating zero, and reads its words. */
		if (token->kind == FE_T_STRING && token->element_size == 1) {
			text = pp_intern(ctx->pp, (const char *)token->bytes, token->element_count - 1);
			fe_advance(&ctx->lexer);
			read_target_words(ctx, text, target);
			count++;
			continue;
		}

		if (token->kind == FE_T_PUNCT) {
			/* A statement or block boundary means the arguments were never closed. */
			if (token->punct == FE_P_SEMICOLON ||
			    token->punct == FE_P_LBRACE ||
			    token->punct == FE_P_RBRACE)
				break;

			/* A parenthesis changes the depth. */
			if (token->punct == FE_P_LPAREN)
				depth++;
			else if (token->punct == FE_P_RPAREN)
				depth--;
		}

		fe_advance(&ctx->lexer);
	}

	/* Succeeded: the number of strings. */
	return count;
}

/* Reads the words of one string, which commas separate, into target. */
static void
read_target_words(
	struct fe_ctx *ctx,
	const char *text,
	struct fe_target *target)
{
	const char *word;
	size_t length;
	size_t word_length;

	/* A target without the choice has no such word.  riscv64 has none: its -mgeneral-regs-only is for a whole unit. */
	if ((ctx->target->allowed_features & ZC_FEAT_GENERAL_REGS_ONLY) == 0)
		return;
	if (ctx->target->arch == ZC_ARCH_RISCV64)
		return;

	/* Looks at each word between the commas. */
	word = text;
	for (;;) {
		length = strcspn(word, ",");

		/* The blanks around a word are not part of it. */
		word_length = length;
		while (word_length > 0 && word[0] == ' ') {
			word++;
			length--;
			word_length--;
		}

		while (word_length > 0 && word[word_length - 1] == ' ')
			word_length--;

		/* Each CPU has its own words. */
		if (ctx->target->arch == ZC_ARCH_ARM64)
			read_arm64_word(word, word_length, target);
		else
			read_x86_word(ctx, word, word_length, target);

		/* The string ends with its last word. */
		if (word[length] == '\0')
			break;

		word += length + 1;
	}
}

/*
 * Reads one word of target on x86_64 or i386.
 *
 * On x86_64 general-regs-only, no-sse and no-sse2 take the registers of the
 * floating point away, and a later word that needs SSE2 gives them back: with
 * each of the words here both GCC 14 and clang 19 then make the code of a
 * floating function.  They do it for some others too, arch= after
 * general-regs-only and gfni after no-sse2 among them, which stay refused
 * here.  On i386, where the floating point is that of the x87, only
 * general-regs-only counts and nothing takes it back.
 */
static void
read_x86_word(
	const struct fe_ctx *ctx,
	const char *word,
	size_t length,
	struct fe_target *target)
{
	static const char *const general[] = {"general-regs-only"};
	static const char *const no_sse[] = {"no-sse"};
	static const char *const no_sse2[] = {"no-sse2"};
	static const char *const needs_sse2[] = {
		"sse2", "sse3", "ssse3", "sse4", "sse4.1", "sse4.2", "sse4a", "fma", "fma4", "xop", "f16c", "aes", "pclmul",
		"sha", "sha512", "sm3", "sm4", "vaes", "vpclmulqdq", "kl", "widekl"
	};
	int is_found;
	int different;

	/* The word that both have. */
	is_found = target_word_in(word, length, general, ZC_COUNTOF(general));
	if (is_found != 0)
		target_ask(target, FE_TARGET_GENERAL, 0);

	if (ctx->target->arch != ZC_ARCH_X86_64)
		return;

	/* The words that turn the unit off. */
	is_found = target_word_in(word, length, no_sse, ZC_COUNTOF(no_sse));
	if (is_found != 0)
		target_ask(target, FE_TARGET_NO_SSE, 0);

	is_found = target_word_in(word, length, no_sse2, ZC_COUNTOF(no_sse2));
	if (is_found != 0)
		target_ask(target, FE_TARGET_NO_SSE2, 0);

	/* The words that need it, of which AVX has many. */
	is_found = target_word_in(word, length, needs_sse2, ZC_COUNTOF(needs_sse2));
	different = strncmp(word, "avx", 3);
	if (length >= 3 && different == 0)
		is_found = 1;

	if (is_found != 0)
		target_ask(target, 0, FE_TARGET_GENERAL | FE_TARGET_NO_SSE | FE_TARGET_NO_SSE2);
}

/*
 * Reads one word of target on arm64.
 *
 * The modifiers +nofp and +nosimd, alone or after arch= or cpu=, are refused
 * as they are after -march=.  A later modifier that needs what one took away
 * takes it back, and so does a later arch= or cpu=, which starts the
 * modifiers again.  The modifiers here are not all of them: GCC 14 and clang
 * 19 also take +nofp back with +sha3, +sm4, +sve, +sve2, +i8mm, +bf16 and
 * +fp16fml, after which it stays refused here.  Nothing takes
 * general-regs-only back.
 */
static void
read_arm64_word(
	const char *word,
	size_t length,
	struct fe_target *target)
{
	static const char *const general[] = {"general-regs-only"};
	static const char *const no_fp[] = {"+nofp"};
	static const char *const no_simd[] = {"+nosimd"};
	static const char *const needs_fp[] = {"+fp", "+fp16"};
	static const char *const needs_simd[] = {"+simd", "+crypto", "+aes", "+sha2", "+dotprod", "+rdma"};
	size_t start;
	size_t end;
	int is_found;
	int different;

	/* The word of every target. */
	is_found = target_word_in(word, length, general, ZC_COUNTOF(general));
	if (is_found != 0)
		target_ask(target, FE_TARGET_GENERAL, 0);

	/* The architecture or the CPU, before its modifiers. */
	different = strncmp(word, "arch=", 5);
	if (length >= 5 && different == 0)
		target_ask(target, 0, FE_TARGET_NO_FP | FE_TARGET_NO_SIMD);

	different = strncmp(word, "cpu=", 4);
	if (length >= 4 && different == 0)
		target_ask(target, 0, FE_TARGET_NO_FP | FE_TARGET_NO_SIMD);

	/* Each modifier goes from its plus sign to the next one. */
	start = 0;
	while (start < length) {
		end = start + 1;
		while (end < length && word[end] != '+')
			end++;

		is_found = target_word_in(word + start, end - start, no_fp, ZC_COUNTOF(no_fp));
		if (is_found != 0)
			target_ask(target, FE_TARGET_NO_FP, 0);

		is_found = target_word_in(word + start, end - start, no_simd, ZC_COUNTOF(no_simd));
		if (is_found != 0)
			target_ask(target, FE_TARGET_NO_SIMD, 0);

		is_found = target_word_in(word + start, end - start, needs_fp, ZC_COUNTOF(needs_fp));
		if (is_found != 0)
			target_ask(target, 0, FE_TARGET_NO_FP);

		is_found = target_word_in(word + start, end - start, needs_simd, ZC_COUNTOF(needs_simd));
		if (is_found != 0)
			target_ask(target, 0, FE_TARGET_NO_FP | FE_TARGET_NO_SIMD);

		start = end;
	}
}

/* Adds what one word asks for to target: the words of lost are in force, and those of restored no longer are. */
static void
target_ask(
	struct fe_target *target,
	unsigned lost,
	unsigned restored)
{
	/* The word is after everything target holds. */
	target->lost = (target->lost & ~restored) | lost;
	target->restored = (target->restored & ~lost) | restored;
}

/* Tells whether the length characters at word are one of count names: 1 or 0. */
static int
target_word_in(
	const char *word,
	size_t length,
	const char *const *names,
	size_t count)
{
	size_t name_length;
	size_t index;
	int different;

	/* A word of another length is another word. */
	for (index = 0; index < count; index++) {
		name_length = strlen(names[index]);
		if (length != name_length)
			continue;

		different = strncmp(word, names[index], length);
		if (different == 0)
			return 1;
	}

	/* It is none of them. */
	return 0;
}

/* Returns a word of target that is in force, as it is written, or NULL for none. */
static const char *
target_lost_word(
	const struct fe_target *target)
{
	static const char *const words[] = {"general-regs-only", "no-sse", "no-sse2", "+nofp", "+nosimd"};
	unsigned index;

	/* The words are in the order of their bits. */
	for (index = 0; index < ZC_COUNTOF(words); index++) {
		if ((target->lost & (1U << index)) != 0)
			return words[index];
	}

	/* Nothing takes the registers away. */
	return NULL;
}

/*
 * Carries out #pragma GCC target, push_options, pop_options or reset_options.
 *
 * The strings of target add to the words in force, in parentheses or not.
 * push_options saves the words, pop_options goes back to the ones saved last,
 * and reset_options to the ones of the command line, which are none.
 * visibility pushes and pops the visibility of the declarations after it.
 *
 * Values referenced: the GCC user documentation of the function specific
 * option pragmas.
 */
static void
carry_out_options_pragma(
	struct fe_ctx *ctx,
	const struct fe_pragma *pragma)
{
	struct fe_target_saved *saved;
	struct fe_lexer_saved lexer_saved;
	const char *name;
	unsigned count;
	int different;

	/* #pragma pack keeps its own alignment and stack. */
	different = strcmp(pragma->name, "pack");
	if (different == 0) {
		carry_out_pack_pragma(ctx, pragma);
		return;
	}

	/* The word after GCC names the pragma. */
	name = pragma->tokens[0].spelling;

	/* target adds its words. */
	different = strcmp(name, "target");
	if (different == 0) {
		fe_lexer_push_array(&ctx->lexer, pragma->tokens + 1, pragma->token_count - 1, &pragma->end_loc, &lexer_saved);
		count = read_target_strings(ctx, &ctx->pragma_target);
		fe_lexer_pop(&ctx->lexer, &lexer_saved);
		if (count == 0)
			zc_warning(ctx->diag, &pragma->loc, "'#pragma GCC target' without a string ignored");

		return;
	}

	/* push_options puts the words in force on the stack. */
	different = strcmp(name, "push_options");
	if (different == 0) {
		saved = zc_arena_alloc(&ctx->arena, sizeof(*saved), 8);
		saved->target = ctx->pragma_target;
		saved->next = ctx->target_stack;
		ctx->target_stack = saved;
		return;
	}

	/* visibility keeps its own stack. */
	different = strcmp(name, "visibility");
	if (different == 0) {
		carry_out_visibility_pragma(ctx, pragma);
		return;
	}

	/* reset_options forgets them and leaves the stack. */
	different = strcmp(name, "reset_options");
	if (different == 0) {
		memset(&ctx->pragma_target, 0, sizeof(ctx->pragma_target));
		return;
	}

	/* pop_options takes the last ones off the stack. */
	if (ctx->target_stack == NULL) {
		zc_warning(ctx->diag, &pragma->loc, "'#pragma GCC pop_options' without a '#pragma GCC push_options' ignored");
		return;
	}

	ctx->pragma_target = ctx->target_stack->target;
	ctx->target_stack = ctx->target_stack->next;
}

/*
 * Parses a decimal integer token of #pragma pack: 1, or 0 if not digits.
 *
 * The value is capped above the accepted alignments so a long digit run
 * cannot overflow unsigned before check_pack_align diagnoses it.
 */
static int
parse_pack_number(
	const struct pp_token *token,
	unsigned *value)
{
	size_t index;
	unsigned result;
	char ch;

	/* Rejects anything other than a non-empty preprocessing number. */
	if (token->kind != PP_TOKEN_PP_NUMBER || token->length == 0)
		return 0;

	/* Accumulates decimal digits, capping above the valid pack range. */
	result = 0;
	for (index = 0; index < token->length; index++) {
		ch = token->spelling[index];
		if (ch < '0' || ch > '9')
			return 0;

		if (result < 1000)
			result = result * 10 + (unsigned)(ch - '0');
	}

	/* Reports the parsed decimal value. */
	*value = result;
	return 1;
}

/*
 * Tells whether value is an accepted #pragma pack alignment (0, 1, 2, 4, 8
 * or 16): 1 if valid, or 0 after warning when warn is nonzero.
 */
static int
check_pack_align(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	unsigned value,
	int warn)
{
	/* Accepts zero (reset to default) and powers of two up to 16. */
	if (value == 0 ||
	    value == 1 ||
	    value == 2 ||
	    value == 4 ||
	    value == 8 ||
	    value == 16)
		return 1;

	/* Warns and rejects any other alignment value. */
	if (warn != 0)
		zc_warning(ctx->diag, loc, "alignment must be a small power of two, not %u", value);

	return 0;
}

/*
 * Carries out "#pragma pack(push[, id][, N])".
 *
 * Returns 1 when the push succeeded (storing the index after ')' in
 * *consumed), 0 when the alignment was rejected after a warning, or -1
 * when the tokens after "push" are malformed.
 */
static int
carry_out_pack_push(
	struct fe_ctx *ctx,
	const struct fe_pragma *pragma,
	int warn,
	unsigned *consumed)
{
	const struct pp_token *tokens;
	struct fe_pack_saved *saved;
	const char *id;
	unsigned count;
	unsigned index;
	unsigned value;
	int has_value;
	int different;
	int is_number;
	int valid;

	tokens = pragma->tokens;
	count = pragma->token_count;
	id = NULL;
	has_value = 0;
	value = 0;
	index = 2;

	/* Reads the optional identifier and alignment after the comma. */
	if (index < count) {
		different = strcmp(tokens[index].spelling, ",");
		if (different == 0) {
			index++;
			if (index >= count)
				return -1;

			/* A closing parenthesis directly after a comma is malformed. */
			different = strcmp(tokens[index].spelling, ")");
			if (different == 0)
				return -1;

			/* An identifier names the pushed stack entry. */
			if (tokens[index].kind == PP_TOKEN_IDENTIFIER) {
				id = tokens[index].spelling;
				index++;
				if (index < count) {
					different = strcmp(tokens[index].spelling, ",");
					if (different == 0) {
						index++;
						if (index >= count)
							return -1;

						different = strcmp(tokens[index].spelling, ")");
						if (different == 0)
							return -1;
					}
				}
			}

			/* A remaining token before ')' must be the new alignment. */
			if (index < count) {
				different = strcmp(tokens[index].spelling, ")");
				if (different != 0) {
					is_number = parse_pack_number(&tokens[index], &value);
					if (is_number == 0)
						return -1;

					has_value = 1;
					index++;
				}
			}
		}
	}

	/* Requires the closing parenthesis after the push arguments. */
	if (index >= count)
		return -1;

	different = strcmp(tokens[index].spelling, ")");
	if (different != 0)
		return -1;

	index++;

	/* Validates the new alignment before modifying the stack. */
	if (has_value != 0) {
		valid = check_pack_align(ctx, &pragma->loc, value, warn);
		if (valid == 0)
			return 0;
	}

	/* Pushes the current packing alignment and applies the new one if given. */
	saved = zc_arena_alloc(&ctx->arena, sizeof(*saved), 8);
	saved->id = id;
	saved->align = ctx->pack_align;
	saved->next = ctx->pack_stack;
	ctx->pack_stack = saved;
	if (has_value != 0)
		ctx->pack_align = value;

	/* Reports the token index after ')' for trailing-junk detection. */
	*consumed = index;
	return 1;
}

/*
 * Carries out "#pragma pack(pop[, id])".
 *
 * Returns 1 when a matching entry was popped (storing the index after ')' in
 * *consumed), 0 when no matching push existed (after a warning), or -1 when
 * the tokens after "pop" are malformed.
 */
static int
carry_out_pack_pop(
	struct fe_ctx *ctx,
	const struct fe_pragma *pragma,
	int warn,
	unsigned *consumed)
{
	const struct pp_token *tokens;
	struct fe_pack_saved *entry;
	const char *id;
	unsigned count;
	unsigned index;
	int different;

	tokens = pragma->tokens;
	count = pragma->token_count;
	id = NULL;
	index = 2;

	/* Reads the optional stack entry identifier after a comma. */
	if (index < count) {
		different = strcmp(tokens[index].spelling, ",");
		if (different == 0) {
			index++;
			if (index >= count || tokens[index].kind != PP_TOKEN_IDENTIFIER)
				return -1;

			id = tokens[index].spelling;
			index++;
		}
	}

	/* Requires the closing parenthesis after the pop arguments. */
	if (index >= count)
		return -1;

	different = strcmp(tokens[index].spelling, ")");
	if (different != 0)
		return -1;

	index++;

	/* Locates the top entry, or the nearest entry matching the named identifier. */
	entry = ctx->pack_stack;
	if (id != NULL) {
		while (entry != NULL) {
			if (entry->id != NULL) {
				different = strcmp(entry->id, id);
				if (different == 0)
					break;
			}

			entry = entry->next;
		}
	}

	/* Leaves the stack and active alignment unchanged on an unmatched pop. */
	if (entry == NULL) {
		if (warn != 0)
			zc_warning(ctx->diag, &pragma->loc, "'#pragma pack(pop)' encountered without matching push - ignored");

		return 0;
	}

	/* Restores the saved packing alignment and discards entries above it. */
	ctx->pack_align = entry->align;
	ctx->pack_stack = entry->next;

	/* Reports the token index after ')' for trailing-junk detection. */
	*consumed = index;
	return 1;
}

/*
 * Carries out one "#pragma pack(...)" line.
 *
 * Supports pack(), pack(N), pack(show), pack(push[, id][, N]) and
 * pack(pop[, id]).  Invalid alignments, unmatched pops and malformed lines
 * are ignored with a warning; trailing tokens after ')' are warned about
 * while keeping the applied change.
 */
static void
carry_out_pack_pragma(
	struct fe_ctx *ctx,
	const struct fe_pragma *pragma)
{
	const struct pp_token *tokens;
	unsigned count;
	unsigned index;
	unsigned value;
	unsigned shown;
	int different;
	int is_number;
	int valid;
	int status;
	int warn;

	tokens = pragma->tokens;
	count = pragma->token_count;
	warn = (ctx->options->no_warn_pragmas == 0);

	/* Every valid form starts with an opening parenthesis. */
	if (count < 2)
		goto malformed;

	different = strcmp(tokens[0].spelling, "(");
	if (different != 0)
		goto malformed;

	/* Dispatches pack() (reset to default alignment). */
	different = strcmp(tokens[1].spelling, ")");
	if (different == 0) {
		ctx->pack_align = 0;
		index = 2;
		goto check_trailing;
	}

	/* Dispatches pack(show) (report active alignment). */
	different = strcmp(tokens[1].spelling, "show");
	if (different == 0) {
		if (count < 3)
			goto malformed;

		different = strcmp(tokens[2].spelling, ")");
		if (different != 0)
			goto malformed;

		shown = 8;
		if (ctx->pack_align != 0)
			shown = ctx->pack_align;

		if (warn != 0)
			zc_warning(ctx->diag, &pragma->loc, "value of #pragma pack(show) == %u", shown);

		index = 3;
		goto check_trailing;
	}

	/* Dispatches pack(push[, id][, N]). */
	different = strcmp(tokens[1].spelling, "push");
	if (different == 0) {
		status = carry_out_pack_push(ctx, pragma, warn, &index);
		if (status < 0)
			goto malformed;

		if (status == 0)
			return;

		goto check_trailing;
	}

	/* Dispatches pack(pop[, id]). */
	different = strcmp(tokens[1].spelling, "pop");
	if (different == 0) {
		status = carry_out_pack_pop(ctx, pragma, warn, &index);
		if (status < 0)
			goto malformed;

		if (status == 0)
			return;

		goto check_trailing;
	}

	/* Dispatches pack(N) (set active alignment, or reset for 0). */
	is_number = parse_pack_number(&tokens[1], &value);
	if (is_number == 0 || count < 3)
		goto malformed;

	different = strcmp(tokens[2].spelling, ")");
	if (different != 0)
		goto malformed;

	valid = check_pack_align(ctx, &pragma->loc, value, warn);
	if (valid == 0)
		return;

	ctx->pack_align = value;
	index = 3;

check_trailing:
	/* Warns about extra tokens after ')' while keeping the applied change. */
	if (index < count && warn != 0)
		zc_warning(ctx->diag, &tokens[index].loc, "junk at end of '#pragma pack'");

	return;

malformed:
	/* Reports a malformed #pragma pack line and leaves the state unchanged. */
	if (warn != 0)
		zc_warning(ctx->diag, &pragma->loc, "malformed '#pragma pack' - ignored");
}

/*
 * Carries out "#pragma GCC visibility push(NAME)" or "pop".
 *
 * The words of the line are compared by their spelling, not as tokens of the
 * front end, where "default" is a keyword.  A line that is not one of the two
 * forms is ignored with a warning; tokens after a form are warned about and
 * the form still takes effect.
 *
 * Values referenced: the GCC user documentation of the visibility pragma.
 */
static void
carry_out_visibility_pragma(
	struct fe_ctx *ctx,
	const struct fe_pragma *pragma)
{
	struct fe_visibility_saved *saved;
	const struct pp_token *tokens;
	const char *word;
	size_t count;
	size_t index;
	unsigned used;
	unsigned value;
	int different;
	int found;

	tokens = pragma->tokens;

	/* The word after "visibility" says which of the two forms the line is. */
	word = "";
	if (pragma->token_count >= 2)
		word = tokens[1].spelling;

	/* pop takes the visibility pushed last off the stack. */
	different = strcmp(word, "pop");
	if (different == 0) {
		if (ctx->visibility_stack == NULL) {
			zc_warning(ctx->diag, &pragma->loc, "'#pragma GCC visibility pop' without a push ignored");
			return;
		}

		ctx->visibility_stack = ctx->visibility_stack->next;

		/* The rest of the line is not part of the form. */
		if (pragma->token_count > 2)
			zc_warning(ctx->diag, &pragma->loc, "junk at the end of '#pragma GCC visibility pop'");

		return;
	}

	/* Every other form is push(NAME). */
	different = strcmp(word, "push");
	if (different != 0) {
		zc_warning(ctx->diag, &pragma->loc, "'#pragma GCC visibility' needs push or pop; ignored");
		return;
	}

	/* The name stands between two parentheses. */
	used = 2;
	found = 0;
	if (pragma->token_count > used) {
		different = strcmp(tokens[used].spelling, "(");
		if (different == 0)
			found = 1;
	}

	if (found == 0) {
		zc_warning(ctx->diag, &pragma->loc, "'#pragma GCC visibility push' needs '(' and a visibility; ignored");
		return;
	}

	used++;
	value = ZC_STV_DEFAULT;
	found = 0;
	if (pragma->token_count > used) {
		count = sizeof(visibility_table) / sizeof(visibility_table[0]);
		for (index = 0; index < count; index++) {
			different = strcmp(tokens[used].spelling, visibility_table[index].name);
			if (different == 0) {
				value = visibility_table[index].value;
				found = 1;
			}
		}
	}

	if (found == 0) {
		zc_warning(ctx->diag, &pragma->loc, "'#pragma GCC visibility push' needs default, hidden, protected or internal; ignored");
		return;
	}

	used++;
	found = 0;
	if (pragma->token_count > used) {
		different = strcmp(tokens[used].spelling, ")");
		if (different == 0)
			found = 1;
	}

	if (found == 0) {
		zc_warning(ctx->diag, &pragma->loc, "'#pragma GCC visibility push' needs ')'; ignored");
		return;
	}

	used++;

	/* The rest of the line is not part of the form. */
	if (pragma->token_count > used)
		zc_warning(ctx->diag, &pragma->loc, "junk at the end of '#pragma GCC visibility push'");

	/* Puts the visibility in force on top of the stack. */
	saved = zc_arena_alloc(&ctx->arena, sizeof(*saved), 8);
	saved->visibility = value;
	saved->next = ctx->visibility_stack;
	ctx->visibility_stack = saved;
}

/*
 * Reads deprecated or deprecated("message") and marks attrs, so each use of the name warns.
 *
 * The mark stays when the argument is wrong; the first message given is kept.
 */
static void
apply_deprecated(
	struct fe_ctx *ctx,
	const char *name,
	struct fe_attrs *attrs)
{
	const char *text;
	int has_argument;
	int status;

	attrs->deprecated = 1;

	/* The message is optional. */
	has_argument = is_punct_next(ctx, FE_P_LPAREN);
	if (has_argument == 0)
		return;

	status = attribute_string_argument(ctx, name, &text);
	if (status != 0)
		return;

	/* Succeeded: the reason is part of the warning. */
	if (attrs->deprecated_message == NULL)
		attrs->deprecated_message = text;
}

/*
 * Reads assume(e): one conditional-expression with a scalar value, which the program
 * promises is not zero where the statement stands.
 *
 * The expression is checked and dropped: it is never evaluated, whatever side
 * effects it has, and nothing is derived from the promise, which is always
 * allowed.  A mistake in it is reported and leaves the attribute without an
 * effect.
 *
 * Procedure referenced: [GCC attribute documentation] assume (the statement
 * attribute takes one expression, which is not evaluated).
 */
static void
apply_assume(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	struct fe_attrs *attrs)
{
	struct fe_expr *expr;
	const struct fe_token *token;
	unsigned long errors_before;
	int is_scalar;
	int is_complex;

	/* The attribute was written, so the statement it makes has a meaning even when its argument is wrong. */
	attrs->assume = 1;

	/* The expression is written in parentheses. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_PUNCT || token->punct != FE_P_LPAREN) {
		zc_error(ctx->diag, loc, "attribute '%s' takes one argument", name);
		return;
	}

	fe_advance(&ctx->lexer);

	/* Reads the expression and requires a value that can be compared with zero; the syntax-only mode has no typing. */
	errors_before = ctx->diag->error_count;
	expr = fe_parse_conditional(ctx);
	if (ctx->options->syntax_only == 0) {
		expr = fe_sema_full_expr(ctx, expr);
		expr = fe_sema_rvalue(ctx, expr);
		is_scalar = fe_type_is_scalar(expr->type);
		is_complex = fe_type_is_complex(expr->type);
		if (is_scalar == 0 && is_complex == 0 && ctx->diag->error_count == errors_before)
			zc_error(ctx->diag, &expr->loc, "the argument of attribute '%s' is not a scalar", name);
	}

	/* The closing parenthesis ends the argument; when the expression was wrong the rest of it is read past without another word. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_PUNCT || token->punct != FE_P_RPAREN) {
		if (ctx->diag->error_count == errors_before)
			zc_error(ctx->diag, &token->loc, "attribute '%s' takes one argument", name);

		skip_balanced(ctx, 1);
		return;
	}

	fe_advance(&ctx->lexer);
}

/*
 * Reads "( constant-expression )" after an attribute name: 0 with the value, or -1 after a diagnostic.
 *
 * On -1 the stream is after the argument's closing parenthesis when the
 * parenthesis was there, so the list can go on.
 */
static int
attribute_int_argument(
	struct fe_ctx *ctx,
	const char *name,
	uint64_t *value)
{
	struct fe_expr *expr;
	int accepted;
	int status;

	/* The argument is written in parentheses. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, name);
	if (accepted == 0)
		return -1;

	/* Reads the expression and folds it to an integer. */
	expr = fe_parse_assignment(ctx);
	status = fe_const_int(ctx, expr, "an attribute argument", value);
	if (status == 0) {
		skip_balanced(ctx, 1);
		return -1;
	}

	/* The closing parenthesis ends the argument. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the attribute argument");
	if (accepted == 0) {
		skip_balanced(ctx, 1);
		return -1;
	}

	/* Succeeded: the value is read. */
	return 0;
}

/*
 * Reads "( string-literal )" after an attribute name: 0 with the interned text, or -1 after a diagnostic.
 */
static int
attribute_string_argument(
	struct fe_ctx *ctx,
	const char *name,
	const char **value)
{
	const struct fe_token *token;
	int accepted;

	/* The argument is written in parentheses. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, name);
	if (accepted == 0)
		return -1;

	/* It is one narrow string literal. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_STRING || token->element_size != 1) {
		zc_error(ctx->diag, &token->loc, "attribute '%s' takes a string argument", name);
		skip_balanced(ctx, 1);
		return -1;
	}

	/* Interns the text without its terminating zero. */
	*value = pp_intern(ctx->pp, (const char *)token->bytes, token->element_count - 1);
	fe_advance(&ctx->lexer);

	/* The closing parenthesis ends the argument. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the attribute argument");
	if (accepted == 0) {
		skip_balanced(ctx, 1);
		return -1;
	}

	/* Succeeded: the text is read. */
	return 0;
}

/*
 * Reads over "( ... )" when the next token opens one: balanced parentheses.
 */
static void
skip_attribute_arguments(
	struct fe_ctx *ctx)
{
	int has_arguments;

	/* An attribute without arguments has nothing to skip. */
	has_arguments = is_punct_next(ctx, FE_P_LPAREN);
	if (has_arguments == 0)
		return;

	/* Takes the opening parenthesis and the text up to its partner. */
	fe_advance(&ctx->lexer);
	skip_balanced(ctx, 1);
}

/*
 * Reads the empty parentheses an attribute without arguments may have: 1, or
 * 0 after an error for arguments, which are read past.
 */
static int
attribute_no_arguments(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *shown)
{
	int has_parentheses;
	int closed;

	/* The name alone is the usual form. */
	has_parentheses = is_punct_next(ctx, FE_P_LPAREN);
	if (has_parentheses == 0)
		return 1;

	/* "()" says the same. */
	fe_advance(&ctx->lexer);
	closed = is_punct_next(ctx, FE_P_RPAREN);
	if (closed != 0) {
		fe_advance(&ctx->lexer);
		return 1;
	}

	zc_error(ctx->diag, loc, "the '%s' attribute takes no argument", shown);
	skip_balanced(ctx, 1);

	/* Refused: the attribute has no effect. */
	return 0;
}

/*
 * Reads tokens until depth open parentheses have been closed.
 *
 * It stops at the end of the file and, so that a missing parenthesis cannot
 * eat the rest of the file, before a semicolon or a brace.
 */
static void
skip_balanced(
	struct fe_ctx *ctx,
	unsigned depth)
{
	const struct fe_token *token;

	/* Walks forward, counting the parentheses it passes. */
	while (depth > 0) {
		token = fe_peek(&ctx->lexer, 0);

		/* The end of the file ends the walk. */
		if (token->kind == FE_T_EOF)
			return;

		/* Only punctuators open, close or stop the walk. */
		if (token->kind == FE_T_PUNCT) {
			/* A statement or block boundary means the list was never closed. */
			if (token->punct == FE_P_SEMICOLON ||
			    token->punct == FE_P_LBRACE ||
			    token->punct == FE_P_RBRACE)
				return;

			/* A parenthesis changes the depth. */
			if (token->punct == FE_P_LPAREN)
				depth++;
			else if (token->punct == FE_P_RPAREN)
				depth--;
		}

		fe_advance(&ctx->lexer);
	}
}

/*
 * Tells whether the next token is the punctuator: 1 or 0.
 */
static int
is_punct_next(
	struct fe_ctx *ctx,
	enum fe_punct punct)
{
	const struct fe_token *token;

	/* Looks at the current token. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_PUNCT)
		return 0;

	if (token->punct != punct)
		return 0;

	/* The punctuator is next. */
	return 1;
}

/*
 * Tells whether expr is the stand-in node a reported mistake leaves behind: 1 or 0.
 *
 * The node is an integer constant that carries the context in its symbol
 * field, which is how fe_sema_error marks it.
 */
static int
is_failed_operand(
	const struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	/* Only an integer node carries the mark. */
	if (expr->kind != FE_E_INT)
		return 0;

	if ((const void *)expr->symbol != (const void *)ctx)
		return 0;

	/* The operand is a reported mistake. */
	return 1;
}

/*
 * Types every argument of a builtin call: 0, or -1 when one of them was a reported mistake.
 *
 * With as_values each argument is read as a value (an array or a function
 * becomes a pointer); without, the string literal of a NaN builtin keeps its
 * form.
 */
static int
type_arguments(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	int as_values)
{
	struct fe_expr *typed;
	unsigned index;
	int is_failed;
	int failed;

	failed = 0;

	/* Types the arguments in order, whether or not an earlier one failed. */
	for (index = 0; index < call->arg_count; index++) {
		typed = fe_sema_expr(ctx, call->args[index]);
		is_failed = is_failed_operand(ctx, typed);
		if (is_failed == 0 && as_values != 0)
			typed = fe_sema_rvalue(ctx, typed);

		is_failed = is_failed_operand(ctx, typed);
		if (is_failed != 0)
			failed = 1;

		call->args[index] = typed;
	}

	/* Reports whether any argument is a mistake. */
	if (failed != 0)
		return -1;

	/* Succeeded: every argument is typed. */
	return 0;
}

/*
 * Converts the integer argument number index of a builtin call to type, or reports that it is not an integer: the converted argument, or NULL.
 */
static struct fe_expr *
convert_integer_argument(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	unsigned index,
	const struct fe_type *type)
{
	struct fe_expr *argument;
	struct fe_expr *converted;
	int is_integer;

	/* Only an integer is converted; a pointer or a float is the wrong kind. */
	argument = call->args[index];
	is_integer = fe_type_is_integer(argument->type);
	if (is_integer == 0) {
		zc_error(ctx->diag, &argument->loc, "the argument of '%s' is not an integer", call->name);
		return NULL;
	}

	/* Succeeded: the argument has the wanted type. */
	converted = fe_sema_convert(ctx, argument, type);
	return converted;
}

/*
 * Types __builtin_bswapN: the argument and the result are the unsigned type of that width.
 */
static struct fe_expr *
builtin_bswap(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	enum fe_type_kind kind)
{
	struct fe_expr *converted;
	struct fe_expr *node;
	const struct fe_type *type;

	/* The argument is converted to the unsigned type that the swap works on. */
	type = ctx->basic[kind];
	converted = convert_integer_argument(ctx, call, 0, type);
	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The swapped value has the same type. */
	call->args[0] = converted;
	call->type = type;
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/* Parses the optional integer payload of a NaN builtin string literal into 128 bits. */
static void
parse_nan_payload(
	const struct fe_string *string,
	uint64_t *high,
	uint64_t *low)
{
	const unsigned char *bytes;
	size_t length;
	size_t index;
	uint64_t hi;
	uint64_t lo;
	uint64_t hi8;
	uint64_t lo8;
	uint64_t hi2;
	uint64_t lo2;
	uint64_t carry;
	unsigned base;
	unsigned digit;
	int ch;

	/* Defaults to a zero payload when empty or not a valid integer tag. */
	*high = 0;
	*low = 0;
	if (string == NULL || string->element_size != 1 || string->element_count <= 1)
		return;

	/* Stops at the first terminating NUL byte. */
	bytes = string->bytes;
	length = 0;
	while (length < string->element_count - 1 && bytes[length] != 0)
		length++;

	if (length == 0)
		return;

	/* Determines the base from the C integer prefix: 0x/0X hex, leading 0 octal, else decimal. */
	index = 0;
	base = 10;
	if (length >= 2 && bytes[0] == '0' && (bytes[1] == 'x' || bytes[1] == 'X')) {
		base = 16;
		index = 2;
		if (index == length)
			return;
	} else if (bytes[0] == '0') {
		base = 8;
		index = 1;
	}

	/* Accumulates every digit into the 128-bit payload. */
	hi = 0;
	lo = 0;
	for (; index < length; index++) {
		ch = bytes[index];
		if (ch >= '0' && ch <= '9')
			digit = (unsigned)(ch - '0');
		else if (ch >= 'a' && ch <= 'f')
			digit = (unsigned)(ch - 'a' + 10);
		else if (ch >= 'A' && ch <= 'F')
			digit = (unsigned)(ch - 'A' + 10);
		else
			return;

		if (digit >= base)
			return;

		if (base == 16) {
			hi = (hi << 4) | (lo >> 60);
			lo = (lo << 4) | (uint64_t)digit;
		} else if (base == 8) {
			hi = (hi << 3) | (lo >> 61);
			lo = (lo << 3) | (uint64_t)digit;
		} else {
			hi8 = (hi << 3) | (lo >> 61);
			lo8 = lo << 3;
			hi2 = (hi << 1) | (lo >> 63);
			lo2 = lo << 1;
			lo = lo8 + lo2;
			carry = 0;
			if (lo < lo8)
				carry = 1;

			hi = hi8 + hi2 + carry;
			lo = lo + (uint64_t)digit;
			if (lo < (uint64_t)digit)
				hi++;
		}
	}

	*high = hi;
	*low = lo;
}

/*
 * Folds an infinity or NaN builtin to a floating constant of the type.
 *
 * nan_kind is 0 for infinity, 1 for quiet NaN, and 2 for signaling NaN.
 * A NaN builtin takes a string literal whose optional integer tag sets the
 * NaN payload.
 */
static struct fe_expr *
float_special(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	enum fe_float_const_type type,
	int nan_kind)
{
	struct fe_expr *node;
	struct fe_expr *argument;
	enum fe_type_kind kind;
	enum zc_fp_format format;
	uint64_t payload_high;
	uint64_t payload_low;

	/* A NaN builtin needs the string literal. */
	payload_high = 0;
	payload_low = 0;
	if (nan_kind != 0) {
		/* The argument has to be written as a literal, not computed. */
		argument = call->args[0];
		if (argument->kind != FE_E_STRING) {
			zc_error(ctx->diag, &argument->loc, "the argument of '%s' is not a string literal", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		parse_nan_payload(argument->string, &payload_high, &payload_low);
	}

	/* The constant has the type that the builtin's suffix names. */
	kind = FE_TY_DOUBLE;
	format = ZC_FP_BINARY64;
	if (type == FE_FCT_FLOAT) {
		kind = FE_TY_FLOAT;
		format = ZC_FP_BINARY32;
	} else if (type == FE_FCT_LONG_DOUBLE) {
		kind = FE_TY_LDOUBLE;
		format = ctx->target->long_double_format;
	}

	/* Builds the constant node at the place of the call. */
	node = fe_expr_new(ctx, FE_E_FLOAT, &call->loc);
	node->type = ctx->basic[kind];
	node->float_type = type;
	node->float_value.kind = ZC_FP_INFINITE;
	node->float_value.negative = 0;
	node->float_value.exponent = 0;
	node->float_value.significand_high = 0;
	node->float_value.significand_low = 0;
	if (nan_kind != 0)
		zc_fp_make_nan(&node->float_value, format, 0, nan_kind == 2, payload_high, payload_low);

	/* Succeeded: the floating constant. */
	return node;
}

/*
 * Types __builtin_alloca(size): the size is a size_t and the result a void pointer.
 *
 * A function that calls it addresses its frame through a frame pointer, which
 * the function's flag tells the code generator.
 */
static struct fe_expr *
builtin_alloca(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *converted;
	struct fe_expr *node;

	/* The size is converted to size_t. */
	converted = convert_integer_argument(ctx, call, 0, ctx->size_type);
	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->args[0] = converted;

	/* The memory is untyped, so the result is a pointer to void. */
	call->type = fe_type_pointer(ctx, ctx->basic[FE_TY_VOID]);
	call->is_lvalue = 0;

	/* The function that calls alloca grows its stack by more than its frame. */
	if (ctx->function != NULL)
		ctx->function->calls_alloca = 1;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __builtin_alloca_with_align(size, align_bits): align_bits is an
 * integer constant power of two from 8 to 32768 bits (1 to 4096 bytes).
 */
static struct fe_expr *
builtin_alloca_with_align(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *converted;
	struct fe_expr *align_node;
	struct fe_expr *node;
	uint64_t bits;
	int is_integer;
	int status;

	/* The size converts to size_t. */
	converted = convert_integer_argument(ctx, call, 0, ctx->size_type);
	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->args[0] = converted;

	/* The alignment is an integer constant power of two from 8 to 32768 bits. */
	is_integer = fe_type_is_integer(call->args[1]->type);
	if (is_integer == 0) {
		zc_error(ctx->diag, &call->args[1]->loc, "the argument of '%s' is not an integer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	status = fe_const_int(ctx, call->args[1], "the alignment of __builtin_alloca_with_align", &bits);
	if (status == 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	if (bits < 8 || bits > 32768 || (bits & (bits - 1)) != 0) {
		zc_error(ctx->diag, &call->args[1]->loc, "the alignment of '%s' must be a power of 2 between 8 and 32768 bits", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Stores the byte alignment in args[1] for IR generation. */
	align_node = fe_expr_new(ctx, FE_E_INT, &call->args[1]->loc);
	align_node->type = ctx->size_type;
	align_node->int_type = FE_ICT_ULONG;
	align_node->int_value = bits / 8;
	call->args[1] = align_node;

	call->type = fe_type_pointer(ctx, ctx->basic[FE_TY_VOID]);
	call->is_lvalue = 0;

	if (ctx->function != NULL)
		ctx->function->calls_alloca = 1;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Generates __builtin_alloca_with_align: allocations aligned up to 16 bytes
 * use ir_emit_alloca directly; larger alignments allocate size + align - 16
 * and round the returned address up to align.
 */
static int
irgen_alloca_with_align(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value argument;
	struct ir_operand alloc_size;
	struct ir_operand sum;
	enum ir_type pointer_type;
	uint64_t align;
	uint64_t extra;
	ir_vreg raw;
	ir_vreg vreg;
	ir_vreg result;
	int status;

	status = fe_irgen_rvalue(gen, call->args[0], &argument);
	if (status != 0)
		return -1;

	atomic_open_block(gen);
	pointer_type = ir_pointer_type(gen->module);
	align = call->args[1]->int_value;

	/* All targets guarantee 16-byte stack alignment for ir_emit_alloca. */
	if (align <= 16) {
		result = ir_emit_alloca(&gen->builder, argument.operand, 16);
	} else {
		extra = align - 16;
		if (argument.operand.kind == IR_OPD_IMM) {
			alloc_size = ir_opd_imm(argument.operand.u.imm + extra);
		} else {
			vreg = ir_emit_binary(&gen->builder, IR_ADD, pointer_type, argument.operand, ir_opd_imm(extra));
			alloc_size = ir_opd_vreg(vreg);
		}

		raw = ir_emit_alloca(&gen->builder, alloc_size, 16);
		vreg = ir_emit_binary(&gen->builder, IR_ADD, pointer_type, ir_opd_vreg(raw), ir_opd_imm(align - 1));
		sum = ir_opd_vreg(vreg);
		result = ir_emit_binary(&gen->builder, IR_AND, pointer_type, sum, ir_opd_imm(~(uint64_t)(align - 1)));
	}

	atomic_set_scalar(value, pointer_type, ir_opd_vreg(result));

	/* Succeeded: the aligned stack pointer. */
	return 0;
}

/*
 * Types __builtin_launder(p): returns p with the exact same pointer type for
 * any pointer to an object or void, refusing pointers to functions.
 */
static struct fe_expr *
builtin_launder(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;

	/* Only pointers to objects or void are valid. */
	if (call->args[0]->type->kind != FE_TY_POINTER || call->args[0]->type->base->kind == FE_TY_FUNCTION) {
		zc_error(ctx->diag, &call->args[0]->loc, "the argument of '%s' is not a pointer to an object", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->type = call->args[0]->type;
	call->is_lvalue = 0;

	/* Succeeded: the pointer as typed. */
	return call;
}

/*
 * Types __builtin_ia32_pause(): supported only on x86_64 and i386.
 */
static struct fe_expr *
builtin_ia32_pause(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;

	/* Other targets reject the x86 pause builtin as unsupported. */
	if (ctx->target->arch != ZC_ARCH_X86_64 && ctx->target->arch != ZC_ARCH_I386) {
		zc_error(ctx->diag, &call->loc, "unsupported builtin '%s'", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->type = ctx->basic[FE_TY_VOID];
	call->is_lvalue = 0;

	/* Succeeded: the void pause call. */
	return call;
}

/*
 * Types __builtin_flt_rounds(): returns an int with no arguments.
 */
static struct fe_expr *
builtin_flt_rounds(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	call->type = ctx->basic[FE_TY_INT];
	call->is_lvalue = 0;

	/* Succeeded: the int call. */
	return call;
}

/*
 * Emits a basic volatile IR_ASM instruction with no operands or clobbers.
 */
static void
emit_basic_volatile_asm(
	struct fe_irgen *gen,
	const char *text)
{
	struct ir_asm *inline_asm;

	inline_asm = ir_asm_new(gen->module, 0, 0);
	inline_asm->text = zc_arena_strndup(&gen->module->arena, text, strlen(text));
	inline_asm->flags = IR_ASM_BASIC;
	ir_emit_asm(&gen->builder, inline_asm, IR_FLAG_VOLATILE);
}

/*
 * Generates __builtin_debugtrap(): non-terminating IR_ASM on targets with
 * inline asm support, falling back to ir_emit_trap on other targets.
 */
static int
irgen_debugtrap(
	struct fe_irgen *gen,
	struct fe_value *value)
{
	atomic_open_block(gen);

	/* Emits the target breakpoint instruction without ending the block. */
	switch (gen->ctx->target->arch) {
	case ZC_ARCH_X86_64:
	case ZC_ARCH_I386:
		emit_basic_volatile_asm(gen, "int3");
		break;

	case ZC_ARCH_ARM64:
		emit_basic_volatile_asm(gen, "brk #0xf000");
		break;

	case ZC_ARCH_RISCV64:
		emit_basic_volatile_asm(gen, "ebreak");
		break;

	default:
		ir_emit_trap(&gen->builder);
		break;
	}

	atomic_set_none(value);

	/* Succeeded: the breakpoint instruction. */
	return 0;
}

/*
 * Generates __builtin_ia32_pause(): the x86 pause instruction via IR_ASM.
 */
static int
irgen_ia32_pause(
	struct fe_irgen *gen,
	struct fe_value *value)
{
	atomic_open_block(gen);
	emit_basic_volatile_asm(gen, "pause");
	atomic_set_none(value);

	/* Succeeded: the pause instruction. */
	return 0;
}

/*
 * Generates __builtin_flt_rounds(): reads MXCSR on x86_64, FPCR on arm64
 * and frm on riscv64, returning 1 for soft float or any other target.
 */
static int
irgen_flt_rounds(
	struct fe_irgen *gen,
	struct fe_value *value)
{
	struct ir_asm *inline_asm;
	struct ir_operand addr;
	struct ir_operand table;
	struct ir_operand shift;
	struct ir_operand shifted;
	struct ir_operand res;
	struct ir_operand rmode;
	struct ir_operand plus1;
	struct ir_operand masked;
	struct ir_operand frm32;
	struct ir_operand bad;
	struct ir_operand mask;
	struct ir_operand mapped;
	enum zc_arch arch;
	uint32_t slot;
	ir_vreg addr_vreg;
	ir_vreg reg_val;
	ir_vreg vreg;
	const char *text;

	atomic_open_block(gen);
	arch = gen->ctx->target->arch;

	/* Soft float and targets without an FPU reader default to round-to-nearest (1). */
	if ((gen->module->features & (ZC_FEAT_SOFT_FLOAT | ZC_FEAT_GENERAL_REGS_ONLY)) != 0 ||
	    (arch != ZC_ARCH_X86_64 && arch != ZC_ARCH_ARM64 && arch != ZC_ARCH_RISCV64)) {
		atomic_set_scalar(value, IR_I32, ir_opd_imm(1));
		return 0;
	}

	if (arch == ZC_ARCH_X86_64) {
		/* MXCSR[14:13]: 0=nearest(1), 1=-inf(3), 2=+inf(2), 3=zero(0), packed as 0x2d. */
		slot = ir_slot_new(gen->func, 4, 4, NULL);
		ir_slot_at(gen->func, slot)->scope = gen->builder.scope;
		addr_vreg = ir_emit_slotaddr(&gen->builder, slot);
		addr = ir_opd_vreg(addr_vreg);

		text = "stmxcsr %0";
		inline_asm = ir_asm_new(gen->module, 1, 0);
		inline_asm->text = zc_arena_strndup(&gen->module->arena, text, strlen(text));
		inline_asm->output_count = 1;
		inline_asm->operands[0].letter = 'm';
		inline_asm->operands[0].flags = IR_ASM_OPD_OUT;
		inline_asm->operands[0].type = IR_VOID;
		inline_asm->operands[0].value = addr;
		ir_emit_asm(&gen->builder, inline_asm, IR_FLAG_VOLATILE);

		reg_val = ir_emit_load(&gen->builder, IR_I32, addr, 0, 4, 0);
		shift = bits_binary(gen, IR_LSHR, IR_I32, ir_opd_vreg(reg_val), ir_opd_imm(12));
		shift = bits_binary(gen, IR_AND, IR_I32, shift, ir_opd_imm(6));
		vreg = ir_emit_copy(&gen->builder, IR_I32, ir_opd_imm(0x2d));
		table = ir_opd_vreg(vreg);
		shifted = bits_binary(gen, IR_LSHR, IR_I32, table, shift);
		res = bits_binary(gen, IR_AND, IR_I32, shifted, ir_opd_imm(3));
		atomic_set_scalar(value, IR_I32, res);
		return 0;
	}

	/* arm64 and riscv64 read their 64-bit system/CSR register into a general register output. */
	slot = ir_slot_new(gen->func, 8, 8, NULL);
	ir_slot_at(gen->func, slot)->scope = gen->builder.scope;
	addr_vreg = ir_emit_slotaddr(&gen->builder, slot);
	addr = ir_opd_vreg(addr_vreg);

	text = (arch == ZC_ARCH_ARM64) ? "mrs %0, fpcr" : "csrr %0, frm";
	inline_asm = ir_asm_new(gen->module, 1, 0);
	inline_asm->text = zc_arena_strndup(&gen->module->arena, text, strlen(text));
	inline_asm->output_count = 1;
	inline_asm->operands[0].letter = 'r';
	inline_asm->operands[0].flags = IR_ASM_OPD_OUT;
	inline_asm->operands[0].type = IR_I64;
	inline_asm->operands[0].value = addr;
	ir_emit_asm(&gen->builder, inline_asm, IR_FLAG_VOLATILE);

	reg_val = ir_emit_load(&gen->builder, IR_I64, addr, 0, 8, 0);
	if (arch == ZC_ARCH_ARM64) {
		/* FPCR[23:22]: 0=nearest(1), 1=+inf(2), 2=-inf(3), 3=zero(0) -> (rmode + 1) & 3. */
		rmode = bits_binary(gen, IR_LSHR, IR_I64, ir_opd_vreg(reg_val), ir_opd_imm(22));
		plus1 = bits_binary(gen, IR_ADD, IR_I64, rmode, ir_opd_imm(1));
		masked = bits_binary(gen, IR_AND, IR_I64, plus1, ir_opd_imm(3));
		vreg = ir_emit_convert(&gen->builder, IR_TRUNC, IR_I32, IR_I64, masked);
		res = ir_opd_vreg(vreg);
	} else {
		/* frm[2:0]: 0=nearest(1), 1=zero(0), 2=-inf(3), 3=+inf(2); >3 -> -1. */
		vreg = ir_emit_convert(&gen->builder, IR_TRUNC, IR_I32, IR_I64, ir_opd_vreg(reg_val));
		frm32 = bits_binary(gen, IR_AND, IR_I32, ir_opd_vreg(vreg), ir_opd_imm(7));
		vreg = ir_emit_compare(&gen->builder, IR_ICMP, IR_UGT, IR_I32, frm32, ir_opd_imm(3));
		bad = ir_opd_vreg(vreg);
		vreg = ir_emit_unary(&gen->builder, IR_NEG, IR_I32, bad);
		mask = ir_opd_vreg(vreg);
		mapped = bits_binary(gen, IR_XOR, IR_I32, frm32, ir_opd_imm(1));
		res = bits_binary(gen, IR_OR, IR_I32, mapped, mask);
	}

	atomic_set_scalar(value, IR_I32, res);

	/* Succeeded: the rounding mode. */
	return 0;
}

/*
 * Types __builtin_expect(e, c): both arguments are converted to long and the value is e.
 */
static struct fe_expr *
builtin_expect(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *value;
	struct fe_expr *expected;
	struct fe_expr *node;
	const struct fe_type *type;
	int is_scalar;

	/* The value may be any scalar (a pointer test is common). */
	type = ctx->basic[FE_TY_LONG];
	is_scalar = fe_type_is_scalar(call->args[0]->type);
	if (is_scalar == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "the first argument of '__builtin_expect' is not a scalar");
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Both arguments become long; the expectation has to be an integer. */
	value = fe_sema_convert(ctx, call->args[0], type);
	expected = convert_integer_argument(ctx, call, 1, type);
	if (expected == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The call has the value of its first argument. */
	call->args[0] = value;
	call->args[1] = expected;
	call->type = type;
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __builtin_constant_p(e) and folds it to an int constant: 1 when e
 * folds to a constant (fe_const_probe), 0 otherwise.
 *
 * The call becomes the constant, so e is never evaluated and the call is an
 * integer constant expression itself, as an array size or an enumerator
 * may use it.  An expression with a side effect is not a constant, so it
 * gives 0, as GCC and Clang give.
 *
 * Procedure referenced: GCC 14 manual, 6.63 Other Built-in Functions
 * Provided by GCC (__builtin_constant_p).
 */
static struct fe_expr *
builtin_constant_p(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	int is_constant;

	/* The argument is asked about before the call is rewritten. */
	is_constant = fe_const_probe(ctx, call->args[0]);

	/* The call becomes the constant; the argument is dropped. */
	call->kind = FE_E_INT;
	call->type = ctx->basic[FE_TY_INT];
	call->int_type = FE_ICT_INT;
	call->int_value = (uint64_t)is_constant;
	call->is_lvalue = 0;
	call->args = NULL;
	call->arg_count = 0;

	/* Succeeded: the int constant. */
	return call;
}

/*
 * Types __zcc_unreachable() and __builtin_trap(): a call that has no value and is never reached.
 *
 * The call takes no argument, which the table has checked, and has type
 * void; the code generator ends its block with the unreachable mark.
 *
 * Values referenced: [C23] 7.21.1 (the unreachable macro expands to a void
 * expression; if it is reached the behavior is undefined).
 */
static struct fe_expr *
builtin_unreachable(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	/* The call is a void expression and not an lvalue. */
	call->type = ctx->basic[FE_TY_VOID];
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * How many arguments a builtin may take beyond the number its table entry gives.
 */
static unsigned
builtin_optional_arguments(
	enum fe_builtin builtin)
{
	/* Only the hints of prefetch and the misalignment of assume_aligned are optional. */
	if (builtin == FE_BUILTIN_PREFETCH)
		return 2;

	if (builtin == FE_BUILTIN_ASSUME_ALIGNED)
		return 1;

	return 0;
}

/*
 * Tells whether an argument can stand for a parameter of the type const void *: a pointer, or a null pointer constant, which a prototype converts.
 */
static int
is_address_argument(
	struct fe_ctx *ctx,
	const struct fe_expr *argument)
{
	int is_null;

	/* A pointer of any type converts. */
	if (argument->type->kind == FE_TY_POINTER)
		return 1;

	/* Otherwise only the null pointer constant (0, (void *)0 or nullptr) does. */
	is_null = fe_is_null_pointer_constant(ctx, argument);
	return is_null;
}

/*
 * Types __builtin_expect_with_probability(e, c, p): typed as __builtin_expect(e, c) once p is known to be a constant from 0.0 to 1.0.
 *
 * The probability is a hint that is not used, so the third argument is dropped.
 */
static struct fe_expr *
builtin_expect_probability(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_const constant;
	struct fe_expr *node;
	struct zc_fp zero;
	struct zc_fp one;
	int is_arithmetic;
	int in_range;
	int status;

	/* The probability is a number that is a constant. */
	is_arithmetic = fe_type_is_arithmetic(call->args[2]->type);
	status = 0;
	if (is_arithmetic != 0)
		status = fe_const_eval(ctx, call->args[2], FE_CONST_INITIALIZER, &constant);

	/* An error found while folding, such as a division by zero, has been reported already. */
	if (status < 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Anything else that is not a constant number is refused. */
	if (status == 0 || (constant.kind != FE_CONST_INT && constant.kind != FE_CONST_FLOAT)) {
		zc_error(ctx->diag, &call->args[2]->loc, "the third argument of '%s' is not a constant number", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The probability lies from 0.0 to 1.0; a NaN does not. */
	if (constant.kind == FE_CONST_INT) {
		in_range = constant.bits <= 1 && constant.bits_high == 0;
	} else {
		zc_fp_from_int(0, 0, ZC_FP_BINARY128, &zero);
		zc_fp_from_int(1, 0, ZC_FP_BINARY128, &one);
		status = zc_fp_compare(&constant.fp, &zero);
		in_range = status == 0 || status == 1;
		status = zc_fp_compare(&constant.fp, &one);
		if (status != 0 && status != -1)
			in_range = 0;
	}

	/* A probability outside the range is an error, as it is for clang. */
	if (in_range == 0) {
		zc_error(ctx->diag, &call->args[2]->loc, "the probability of '%s' is outside the range [0.0, 1.0]", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The rest is the typing of expect. */
	call->arg_count = 2;
	call->builtin = FE_BUILTIN_EXPECT;
	node = builtin_expect(ctx, call);

	/* Succeeded: the typed call. */
	return node;
}

/*
 * Types __builtin_assume_aligned(p, a[, m]): the pointer p as a pointer to void; a and m are integers.
 *
 * __builtin_extract_return_addr(p) and __builtin_frob_return_addr(p) are typed the same way, with no further argument, since on every target the address is as it is.
 */
static struct fe_expr *
builtin_assume_aligned(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *converted;
	struct fe_expr *node;
	const struct fe_type *pointer;
	unsigned index;
	int is_address;

	/* The first argument is a pointer or the null pointer constant. */
	is_address = is_address_argument(ctx, call->args[0]);
	if (is_address == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "the first argument of '%s' is not a pointer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	pointer = fe_type_pointer(ctx, ctx->basic[FE_TY_VOID]);
	call->args[0] = fe_sema_convert(ctx, call->args[0], pointer);

	/* The alignment and the misalignment are integers. */
	for (index = 1; index < call->arg_count; index++) {
		converted = convert_integer_argument(ctx, call, index, ctx->size_type);
		if (converted == NULL) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		call->args[index] = converted;
	}

	/* The call has the pointer as its value. */
	call->type = pointer;
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __builtin_assume(e): a void expression whose operand is a scalar and is not evaluated.
 */
static struct fe_expr *
builtin_assume(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	int is_scalar;

	/* The operand is a scalar. */
	is_scalar = fe_type_is_scalar(call->args[0]->type);
	if (is_scalar == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "the argument of '%s' is not a scalar", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The call is a void expression and not an lvalue. */
	call->type = ctx->basic[FE_TY_VOID];
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __builtin_prefetch(p[, rw[, locality]]): a void expression; rw is 0 or 1 and locality 0 to 3, both constants.
 */
static struct fe_expr *
builtin_prefetch(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	uint64_t value;
	unsigned index;
	int is_address;
	int is_integer;
	int status;

	/* The address is a pointer or the null pointer constant. */
	is_address = is_address_argument(ctx, call->args[0]);
	if (is_address == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "the first argument of '%s' is not a pointer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The hints are integer constants in their ranges. */
	for (index = 1; index < call->arg_count; index++) {
		is_integer = fe_type_is_integer(call->args[index]->type);
		if (is_integer == 0) {
			zc_error(ctx->diag, &call->args[index]->loc, "the argument of '%s' is not an integer", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		status = fe_const_int(ctx, call->args[index], "the hint of __builtin_prefetch", &value);
		if (status == 0) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		if (value > (index == 1 ? 1U : 3U)) {
			zc_error(ctx->diag, &call->args[index]->loc, "the hint of '%s' is out of range", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* The call is a void expression and not an lvalue. */
	call->type = ctx->basic[FE_TY_VOID];
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __builtin_object_size(p, t) and __builtin_dynamic_object_size(p, t) and folds them to a size_t constant.
 *
 * No analysis of the pointer is made, so the size is unknown: the largest
 * size_t for t of 0 or 1, and 0 for t of 2 or 3, which is the answer the
 * manual gives when it does not know.  p is never evaluated.
 */
static struct fe_expr *
builtin_object_size(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	uint64_t type;
	uint64_t bytes;
	const char *what;
	int is_address;
	int is_integer;
	int status;

	/* The first argument is a pointer; the null pointer constant 0 is one, as it is for a prototype. */
	is_address = is_address_argument(ctx, call->args[0]);
	if (is_address == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "the first argument of '%s' is not a pointer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The kind of the size is an integer constant from 0 to 3. */
	is_integer = fe_type_is_integer(call->args[1]->type);
	if (is_integer == 0) {
		zc_error(ctx->diag, &call->args[1]->loc, "the argument of '%s' is not an integer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The report of a kind that is not a constant names the builtin that was called. */
	what = "the second argument of __builtin_object_size";
	if (call->builtin == FE_BUILTIN_DYNAMIC_OBJECT_SIZE)
		what = "the second argument of __builtin_dynamic_object_size";

	/* Folds the kind. */
	status = fe_const_int(ctx, call->args[1], what, &type);
	if (status == 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	if (type > 3) {
		zc_error(ctx->diag, &call->args[1]->loc, "the second argument of '%s' is out of range", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The unknown size, masked to the width of size_t. */
	bytes = fe_type_size(ctx, ctx->size_type, &call->loc);
	call->int_value = 0;
	if (type < 2)
		call->int_value = bytes >= 8 ? UINT64_MAX : (((uint64_t)1 << (bytes * 8)) - 1);

	/* The call becomes the constant; the arguments are dropped. */
	call->kind = FE_E_INT;
	call->type = ctx->size_type;
	call->int_type = FE_ICT_ULLONG;
	if (ctx->size_type->kind == FE_TY_ULONG)
		call->int_type = FE_ICT_ULONG;
	else if (ctx->size_type->kind == FE_TY_UINT)
		call->int_type = FE_ICT_UINT;

	call->is_lvalue = 0;
	call->args = NULL;
	call->arg_count = 0;

	/* Succeeded: the size_t constant. */
	return call;
}

/*
 * Types __builtin_cpu_init(), __builtin_cpu_supports("f") and __builtin_cpu_is("c").
 *
 * The cpu is not asked: every query folds to the int 0, so the program takes
 * its code for a cpu without the feature, which is correct on every cpu.
 */
static struct fe_expr *
builtin_cpu(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;

	/* A call to init is a void expression and not an lvalue. */
	if (call->builtin == FE_BUILTIN_CPU_INIT) {
		call->type = ctx->basic[FE_TY_VOID];
		call->is_lvalue = 0;
		return call;
	}

	/* The name asked about is a string literal. */
	if (call->args[0]->kind != FE_E_STRING) {
		zc_error(ctx->diag, &call->args[0]->loc, "the argument of '%s' is not a string literal", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The call becomes the constant 0; the argument is dropped. */
	call->kind = FE_E_INT;
	call->type = ctx->basic[FE_TY_INT];
	call->int_type = FE_ICT_INT;
	call->int_value = 0;
	call->is_lvalue = 0;
	call->args = NULL;
	call->arg_count = 0;

	/* Succeeded: the int constant. */
	return call;
}

/*
 * Types __builtin_frame_address(level) and __builtin_return_address(level): a pointer to void, for level 0 only.
 *
 * Every function of the targets that support it keeps a frame pointer, so
 * the answer for level 0 of the frame address is that register, and the
 * return address is read from the frame.  The frames above are not
 * followed.
 */
static struct fe_expr *
builtin_frame_address(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	uint64_t level;
	int is_integer;
	int status;

	/* The level is an integer constant. */
	is_integer = fe_type_is_integer(call->args[0]->type);
	if (is_integer == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "the argument of '%s' is not an integer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	status = fe_const_int(ctx, call->args[0], "the argument of the builtin", &level);
	if (status == 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Only the frame of this function is known. */
	if (level != 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "only level 0 of %s is supported", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The result is a pointer to void and not an lvalue. */
	call->type = fe_type_pointer(ctx, ctx->basic[FE_TY_VOID]);
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __builtin_unwind_init(): a void expression with no argument.
 */
static struct fe_expr *
builtin_unwind_init(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	/* The call is a void expression and not an lvalue. */
	call->type = ctx->basic[FE_TY_VOID];
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __builtin___clear_cache(begin, end): both arguments are pointers to objects and the call is a void expression.
 *
 * Values referenced: the GCC manual "Other Built-in Functions Provided by
 * GCC" (the arguments are the addresses of the first byte of the range and
 * of the byte after it, and the type of the call is void).
 */
static struct fe_expr *
builtin_clear_cache(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	unsigned index;

	/* Each argument is a pointer, and not a pointer to a function. */
	for (index = 0;
	     index < 2;
	     index++) {
		if (call->args[index]->type->kind != FE_TY_POINTER || call->args[index]->type->base->kind == FE_TY_FUNCTION) {
			zc_error(ctx->diag, &call->args[index]->loc, "the argument of '%s' is not a pointer to an object", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* The call is a void expression and not an lvalue. */
	call->type = ctx->basic[FE_TY_VOID];
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __builtin_add_overflow, __builtin_sub_overflow and __builtin_mul_overflow(a, b, res).
 *
 * The first two arguments are integers of any type, and the third is a
 * pointer to a modifiable integer that is neither an enumeration nor a
 * _Bool.  No integer is wider than 64 bits.  The result is a _Bool.
 *
 * Values referenced: the GCC manual "Built-in Functions to Perform
 * Arithmetic with Overflow Checking" (the operands and the result of the
 * three builtins).
 */
static struct fe_expr *
builtin_overflow(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	const struct fe_type *target;
	unsigned index;
	int is_integer;
	int is_int128;

	/* The operands are integers that fit 64 bits. */
	for (index = 0;
	     index < 2;
	     index++) {
		is_int128 = fe_type_is_int128(call->args[index]->type);
		if (is_int128 != 0) {
			zc_error(ctx->diag, &call->args[index]->loc, "'%s' does not support 128-bit integers", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		is_integer = fe_type_is_integer(call->args[index]->type);
		if (is_integer == 0 || call->args[index]->type->kind == FE_TY_BITINT || call->args[index]->type->kind == FE_TY_UBITINT) {
			zc_error(ctx->diag, &call->args[index]->loc, "the argument of '%s' is not an integer", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* The result is stored through a pointer to an integer. */
	if (call->args[2]->type->kind != FE_TY_POINTER) {
		zc_error(ctx->diag, &call->args[2]->loc, "the third argument of '%s' is not a pointer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	target = call->args[2]->type->base;
	is_int128 = fe_type_is_int128(target);
	if (is_int128 != 0) {
		zc_error(ctx->diag, &call->args[2]->loc, "'%s' does not support 128-bit integers", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	is_integer = fe_type_is_integer(target);
	if (is_integer == 0 || target->kind == FE_TY_BOOL || target->kind == FE_TY_ENUM || target->kind == FE_TY_BITINT || target->kind == FE_TY_UBITINT) {
		zc_error(ctx->diag, &call->args[2]->loc, "the third argument of '%s' does not point to an integer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	if ((target->quals & FE_QUAL_CONST) != 0) {
		zc_error(ctx->diag, &call->args[2]->loc, "the third argument of '%s' points to a const object", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The answer is a _Bool and not an lvalue. */
	call->type = ctx->basic[FE_TY_BOOL];
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types the eighteen typed overflow builtins: both numeric arguments convert
 * to the named type by the rules of assignment, and the third points to that
 * type (without const) so the generic checker and generator finish the rest.
 */
static struct fe_expr *
builtin_typed_overflow(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	const struct typed_overflow_entry *entry;
	struct fe_expr *converted;
	struct fe_expr *node;
	const struct fe_type *expected;
	const struct fe_type *pointee;
	size_t count;
	size_t index;
	int different;
	int failed;
	int compatible;

	/* Finds the generic operation and the integer type for the spelling. */
	entry = NULL;
	count = sizeof(typed_overflow_table) / sizeof(typed_overflow_table[0]);
	for (index = 0;
	     index < count;
	     index++) {
		different = strcmp(call->name, typed_overflow_table[index].name);
		if (different == 0) {
			entry = &typed_overflow_table[index];
			break;
		}
	}

	if (entry == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Converts the two value arguments to the fixed type by the assignment rules. */
	expected = ctx->basic[entry->type_kind];
	failed = 0;
	for (index = 0;
	     index < 2;
	     index++) {
		converted = fe_sema_assign_convert(ctx, call->args[index], expected, "argument");
		if (is_failed_operand(ctx, converted) != 0)
			failed = 1;

		call->args[index] = converted;
	}

	if (failed != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The third argument must point to a non-const object of the exact integer type. */
	if (call->args[2]->type->kind != FE_TY_POINTER) {
		zc_error(ctx->diag, &call->args[2]->loc, "the third argument of '%s' is not a pointer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	pointee = call->args[2]->type->base;
	if ((pointee->quals & FE_QUAL_CONST) != 0) {
		zc_error(ctx->diag, &call->args[2]->loc, "the third argument of '%s' points to a const object", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	compatible = 0;
	if (pointee->kind != FE_TY_ENUM)
		compatible = fe_type_compatible_unqualified(pointee, expected);

	if (compatible == 0) {
		zc_error(ctx->diag, &call->args[2]->loc, "the third argument of '%s' has an incompatible pointer type", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Hands off to the generic overflow typing; IR generation stays shared. */
	call->builtin = entry->operation;
	node = builtin_overflow(ctx, call);

	/* Succeeded: the typed generic overflow call. */
	return node;
}

/*
 * Types __builtin_{add,sub,mul}_overflow_p(a, b, c): c is an integer or
 * bit-field whose value is not evaluated, and constant a and b fold to a
 * _Bool constant expression.
 */
static struct fe_expr *
builtin_overflow_p(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	const struct fe_type *target;
	uint64_t folded;
	unsigned index;
	int is_integer;
	int is_int128;
	int is_folded;

	/* The first two operands are integers that fit 64 bits. */
	for (index = 0;
	     index < 2;
	     index++) {
		is_int128 = fe_type_is_int128(call->args[index]->type);
		if (is_int128 != 0) {
			zc_error(ctx->diag, &call->args[index]->loc, "'%s' does not support 128-bit integers", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		is_integer = fe_type_is_integer(call->args[index]->type);
		if (is_integer == 0 || call->args[index]->type->kind == FE_TY_BITINT || call->args[index]->type->kind == FE_TY_UBITINT) {
			zc_error(ctx->diag, &call->args[index]->loc, "the argument of '%s' is not an integer", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* The third argument supplies only the target integer type or bit-field width. */
	target = call->args[2]->type->unqualified;
	is_int128 = fe_type_is_int128(target);
	if (is_int128 != 0) {
		zc_error(ctx->diag, &call->args[2]->loc, "'%s' does not support 128-bit integers", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	is_integer = fe_type_is_integer(target);
	if (is_integer == 0 || target->kind == FE_TY_BOOL || target->kind == FE_TY_ENUM || target->kind == FE_TY_BITINT || target->kind == FE_TY_UBITINT) {
		zc_error(ctx->diag, &call->args[2]->loc, "the third argument of '%s' is not an integer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The answer is a _Bool and not an lvalue. */
	call->type = ctx->basic[FE_TY_BOOL];
	call->is_lvalue = 0;

	/* Constant operands fold to an integral constant expression; c is not evaluated. */
	is_folded = overflow_fold_p(ctx, call, &folded);
	if (is_folded != 0) {
		call->kind = FE_E_INT;
		call->int_type = FE_ICT_BOOL;
		call->int_value = folded;
		call->args = NULL;
		call->arg_count = 0;
	}

	/* Succeeded: the typed call, or the folded _Bool constant. */
	return call;
}

/*
 * Folds __builtin_{add,sub,mul}_overflow_p when its two operand arguments are
 * integer constants: 1 with *folded holding 0 or 1, else 0.
 */
static int
overflow_fold_p(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	uint64_t *folded)
{
	struct fe_const first_const;
	struct fe_const second_const;
	const struct fe_type *target;
	uint64_t val_a;
	uint64_t val_b;
	uint64_t mag_a;
	uint64_t mag_b;
	uint64_t mag;
	uint64_t positive_limit;
	uint64_t limit;
	uint64_t unsigned_max;
	unsigned neg_a;
	unsigned neg_b;
	unsigned neg;
	unsigned carry;
	unsigned bits;
	int a_signed;
	int b_signed;
	int target_signed;
	int is_constant;
	int status;

	/* Only constant operands fold; c is never evaluated. */
	is_constant = fe_const_probe(ctx, call->args[0]);
	if (is_constant == 0)
		return 0;

	is_constant = fe_const_probe(ctx, call->args[1]);
	if (is_constant == 0)
		return 0;

	status = fe_const_eval(ctx, call->args[0], FE_CONST_INTEGRAL, &first_const);
	if (status != 1 || first_const.kind != FE_CONST_INT)
		return 0;

	status = fe_const_eval(ctx, call->args[1], FE_CONST_INTEGRAL, &second_const);
	if (status != 1 || second_const.kind != FE_CONST_INT)
		return 0;

	/* Splits each 64-bit operand into sign and unsigned magnitude without UB. */
	a_signed = fe_type_is_signed(ctx, call->args[0]->type);
	b_signed = fe_type_is_signed(ctx, call->args[1]->type);
	val_a = first_const.bits;
	val_b = second_const.bits;
	neg_a = 0;
	mag_a = val_a;
	if (a_signed != 0 && (val_a >> 63) != 0) {
		neg_a = 1;
		mag_a = (uint64_t)0 - val_a;
	}

	neg_b = 0;
	mag_b = val_b;
	if (b_signed != 0 && (val_b >> 63) != 0) {
		neg_b = 1;
		mag_b = (uint64_t)0 - val_b;
	}

	/* Computes the exact sign, magnitude and 64-bit carry of the operation. */
	carry = 0;
	if (call->builtin == FE_BUILTIN_MUL_OVERFLOW_P) {
		neg = neg_a ^ neg_b;
		mag = mag_a * mag_b;
		if (mag_a != 0 && mag_b > (~(uint64_t)0) / mag_a)
			carry = 1;
	} else {
		if (call->builtin == FE_BUILTIN_SUB_OVERFLOW_P)
			neg_b ^= 1U;

		if (neg_a == neg_b) {
			neg = neg_a;
			mag = mag_a + mag_b;
			if (mag < mag_a)
				carry = 1;
		} else if (mag_a >= mag_b) {
			neg = neg_a;
			mag = mag_a - mag_b;
		} else {
			neg = neg_b;
			mag = mag_b - mag_a;
		}
	}

	/* Finds the bit width and signedness of the target type or bit-field. */
	target = call->args[2]->type->unqualified;
	target_signed = fe_type_is_signed(ctx, target);
	if (call->args[2]->is_bitfield != 0 && call->args[2]->member != NULL)
		bits = call->args[2]->member->bit_width;
	else
		bits = (unsigned)(fe_type_size(ctx, target, &call->loc) * 8);

	/* Checks whether the mathematical result fits in that range. */
	*folded = 0;
	if (carry != 0) {
		*folded = 1;
		return 1;
	}

	if (target_signed != 0) {
		if (bits == 64)
			positive_limit = ((uint64_t)1 << 63) - 1;
		else
			positive_limit = ((uint64_t)1 << (bits - 1)) - 1;

		limit = positive_limit + neg;
		if (mag > limit)
			*folded = 1;
	} else {
		unsigned_max = ~(uint64_t)0;
		if (bits < 64)
			unsigned_max = ((uint64_t)1 << bits) - 1;

		if (mag > unsigned_max || (neg != 0 && mag != 0))
			*folded = 1;
	}

	/* Succeeded: whether the operation overflows. */
	return 1;
}

/*
 * Generates __builtin_frame_address(0): the frame pointer of the function.
 */
static int
irgen_frame_address(
	struct fe_irgen *gen,
	struct fe_value *value)
{
	ir_vreg result;

	/* Opens a block when the code after a jump has none, then reads the register. */
	atomic_open_block(gen);
	result = ir_emit_frameaddr(&gen->builder);
	atomic_set_scalar(value, ir_pointer_type(gen->module), ir_opd_vreg(result));

	/* Succeeded: the frame pointer. */
	return 0;
}

/*
 * Generates __builtin_return_address(0): the address the function returns to.
 */
static int
irgen_return_address(
	struct fe_irgen *gen,
	struct fe_value *value)
{
	ir_vreg result;

	/* Opens a block when the code after a jump has none, then reads the address. */
	atomic_open_block(gen);
	result = ir_emit_retaddr(&gen->builder);
	atomic_set_scalar(value, ir_pointer_type(gen->module), ir_opd_vreg(result));

	/* Succeeded: the return address. */
	return 0;
}

/*
 * Generates __builtin___clear_cache(begin, end).
 *
 * The two arguments are computed for their effects.  The x86_64 and i386
 * keep instruction fetch coherent with stores, so no instruction follows;
 * every other target calls the library function __clear_cache(begin, end).
 */
static int
irgen_clear_cache(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value begin;
	struct fe_value end;
	struct ir_operand operands[2];
	enum ir_type types[2];
	int status;

	/* Computes both arguments, in order. */
	status = fe_irgen_rvalue(gen, call->args[0], &begin);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[1], &end);
	if (status != 0)
		return -1;

	/* The instruction caches of these two targets need no maintenance. */
	if (gen->ctx->target->arch != ZC_ARCH_X86_64 && gen->ctx->target->arch != ZC_ARCH_I386) {
		operands[0] = begin.operand;
		operands[1] = end.operand;
		types[0] = ir_pointer_type(gen->module);
		types[1] = types[0];
		atomic_open_block(gen);
		atomic_library_call(gen, "__clear_cache", 2, operands, types, 0);
	}

	/* The call has no value. */
	atomic_set_none(value);

	/* Succeeded: the range is handled. */
	return 0;
}

/*
 * Emits a binary operation on 64-bit numbers and returns its result.
 *
 * An operation on two constants is done here, and a constant that is the
 * left operand of an operation that is not commutative is first put in a
 * register, so the back ends meet the forms they all accept.
 */
static struct ir_operand
overflow_binary(
	struct fe_irgen *gen,
	enum ir_op op,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_operand swap;
	uint64_t x;
	uint64_t y;
	uint64_t z;
	ir_vreg result;

	/* Two constants give a constant. */
	if (left.kind == IR_OPD_IMM && right.kind == IR_OPD_IMM) {
		x = left.u.imm;
		y = right.u.imm;
		z = 0;
		switch (op) {
		case IR_ADD:
			z = x + y;
			break;

		case IR_SUB:
			z = x - y;
			break;

		case IR_MUL:
			z = x * y;
			break;

		case IR_AND:
			z = x & y;
			break;

		case IR_OR:
			z = x | y;
			break;

		case IR_XOR:
			z = x ^ y;
			break;

		case IR_UDIV:
			z = x / y;
			break;

		case IR_LSHR:
			z = x >> y;
			break;

		case IR_ASHR:
			z = (uint64_t)((int64_t)x >> y);
			break;

		case IR_MULHU:
			z = ir_mulh64(x, y, 0);
			break;

		default:
			zc_internal_error(__FILE__, __LINE__, "constant overflow operation");
			break;
		}

		return ir_opd_imm(z);
	}

	/* A commutative operation takes its constant on the right. */
	if (left.kind == IR_OPD_IMM && (op == IR_ADD || op == IR_MUL || op == IR_MULHU || op == IR_AND || op == IR_OR || op == IR_XOR)) {
		swap = left;
		left = right;
		right = swap;
	}

	/* The other operations take a register on the left. */
	if (left.kind == IR_OPD_IMM) {
		result = ir_emit_copy(&gen->builder, IR_I64, left);
		left = ir_opd_vreg(result);
	}

	result = ir_emit_binary(&gen->builder, op, IR_I64, left, right);
	return ir_opd_vreg(result);
}

/*
 * Emits a comparison of 64-bit numbers and returns its 0 or 1 widened to 64 bits.
 *
 * A comparison of two constants is done here; a constant on the left is
 * moved to the right with the condition turned round.
 */
static struct ir_operand
overflow_compare(
	struct fe_irgen *gen,
	enum ir_cond cond,
	struct ir_operand left,
	struct ir_operand right)
{
	struct ir_operand swap;
	uint64_t x;
	uint64_t y;
	uint64_t z;
	ir_vreg flag;
	ir_vreg wide;

	/* Two constants give a constant. */
	if (left.kind == IR_OPD_IMM && right.kind == IR_OPD_IMM) {
		x = left.u.imm;
		y = right.u.imm;
		z = 0;
		switch (cond) {
		case IR_EQ:
			z = (x == y);
			break;

		case IR_NE:
			z = (x != y);
			break;

		case IR_ULT:
			z = (x < y);
			break;

		case IR_ULE:
			z = (x <= y);
			break;

		case IR_UGT:
			z = (x > y);
			break;

		case IR_UGE:
			z = (x >= y);
			break;

		default:
			zc_internal_error(__FILE__, __LINE__, "constant overflow comparison");
			break;
		}

		return ir_opd_imm(z);
	}

	/* The constant is the right operand. */
	if (left.kind == IR_OPD_IMM) {
		swap = left;
		left = right;
		right = swap;
		switch (cond) {
		case IR_ULT:
			cond = IR_UGT;
			break;

		case IR_ULE:
			cond = IR_UGE;
			break;

		case IR_UGT:
			cond = IR_ULT;
			break;

		case IR_UGE:
			cond = IR_ULE;
			break;

		default:
			break;
		}
	}

	flag = ir_emit_compare(&gen->builder, IR_ICMP, cond, IR_I64, left, right);
	wide = ir_emit_convert(&gen->builder, IR_ZEXT, IR_I64, IR_I32, ir_opd_vreg(flag));
	return ir_opd_vreg(wide);
}

/* Returns first where the 0 or 1 flag is 1 and second where it is 0, computed on 64 bits with a mask. */
static struct ir_operand
overflow_select(
	struct fe_irgen *gen,
	struct ir_operand flag,
	struct ir_operand first,
	struct ir_operand second)
{
	struct ir_operand mask;
	struct ir_operand difference;
	ir_vreg negated;

	/* A flag known now picks one of them now. */
	if (flag.kind == IR_OPD_IMM) {
		if (flag.u.imm != 0)
			return first;

		return second;
	}

	/* The mask is all ones for a flag of 1; the result is second with the differing bits taken from first under the mask. */
	negated = ir_emit_unary(&gen->builder, IR_NEG, IR_I64, flag);
	mask = ir_opd_vreg(negated);
	difference = overflow_binary(gen, IR_XOR, first, second);
	difference = overflow_binary(gen, IR_AND, difference, mask);
	return overflow_binary(gen, IR_XOR, second, difference);
}

/* Cuts a 64-bit value to the integer type given, which is narrower or the same. */
static struct ir_operand
overflow_cut(
	struct fe_irgen *gen,
	struct ir_operand operand,
	enum ir_type type)
{
	ir_vreg cut;
	uint64_t bits;

	/* The same width needs nothing. */
	if (type == IR_I64)
		return operand;

	/* A constant is cut here. */
	if (operand.kind == IR_OPD_IMM) {
		bits = ir_type_size(type) * 8;
		return ir_opd_imm(operand.u.imm & (((uint64_t)1 << bits) - 1));
	}

	cut = ir_emit_convert(&gen->builder, IR_TRUNC, type, IR_I64, operand);
	return ir_opd_vreg(cut);
}

/* Widens an integer value to 64 bits by the sign of its C type, so its value is kept. */
static struct ir_operand
overflow_widen(
	struct fe_irgen *gen,
	struct fe_value *operand,
	int is_signed)
{
	ir_vreg wide;
	enum ir_op op;
	uint64_t bits;
	uint64_t mask;
	uint64_t wide_value;

	/* A 64-bit value is as wide as it gets. */
	if (operand->type == IR_I64)
		return operand->operand;

	/* A constant is widened here: its bits are cut to the width and the sign bit is copied upward. */
	if (operand->operand.kind == IR_OPD_IMM) {
		bits = ir_type_size(operand->type) * 8;
		mask = ((uint64_t)1 << bits) - 1;
		wide_value = operand->operand.u.imm & mask;
		if (is_signed != 0 && (wide_value >> (bits - 1)) != 0)
			wide_value |= ~mask;

		return ir_opd_imm(wide_value);
	}

	op = IR_ZEXT;
	if (is_signed != 0)
		op = IR_SEXT;

	wide = ir_emit_convert(&gen->builder, op, IR_I64, operand->type, operand->operand);
	return ir_opd_vreg(wide);
}

/*
 * Splits a 64-bit value into its sign (1 for negative) and its size (the absolute value as an unsigned number).
 *
 * An unsigned value is its own size and is never negative.
 */
static void
overflow_split(
	struct fe_irgen *gen,
	struct ir_operand value,
	int is_signed,
	struct ir_operand *negative,
	struct ir_operand *magnitude)
{
	struct ir_operand mask;
	struct ir_operand flipped;

	/* An unsigned number has no sign. */
	if (is_signed == 0) {
		*negative = ir_opd_imm(0);
		*magnitude = value;
		return;
	}

	/* The mask is all ones for a negative value; the size is (value xor mask) - mask. */
	mask = overflow_binary(gen, IR_ASHR, value, ir_opd_imm(63));
	*negative = overflow_binary(gen, IR_LSHR, value, ir_opd_imm(63));
	flipped = overflow_binary(gen, IR_XOR, value, mask);
	*magnitude = overflow_binary(gen, IR_SUB, flipped, mask);
}

/*
 * Generates the three overflow builtins.
 *
 * The numbers a and b are widened to 64 bits (which keeps their values) and
 * split into a sign and a size.  The sign and the size of the true result
 * are found from these without a wider number: the sizes are added, or
 * subtracted the smaller from the larger, or multiplied, and a carry out of
 * 64 bits or a product that does not fit is an overflow (two numbers of at
 * most 32 bits make a product that always fits).  The result
 * overflows when it is outside the range of the type res points to.  What is
 * stored is the 64-bit result cut to that type, which is the true result
 * modulo the type's width.
 *
 * Values referenced: the GCC manual "Built-in Functions to Perform
 * Arithmetic with Overflow Checking".
 */
static int
irgen_overflow(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	const struct fe_type *target;
	uint64_t size;
	unsigned bits;
	int store;
	int status;

	/* The pointer forms evaluate the destination and store the cut result; the _p forms inspect only the target's range. */
	if (call->builtin == FE_BUILTIN_ADD_OVERFLOW ||
	    call->builtin == FE_BUILTIN_SUB_OVERFLOW ||
	    call->builtin == FE_BUILTIN_MUL_OVERFLOW) {
		store = 1;
		target = call->args[2]->type->base->unqualified;
		size = fe_type_size(gen->ctx, target, &call->loc);
		bits = (unsigned)(size * 8);
	} else {
		store = 0;
		target = call->args[2]->type->unqualified;
		if (call->args[2]->is_bitfield != 0 && call->args[2]->member != NULL) {
			bits = call->args[2]->member->bit_width;
		} else {
			size = fe_type_size(gen->ctx, target, &call->loc);
			bits = (unsigned)(size * 8);
		}
	}

	status = irgen_overflow_core(gen, call, target, bits, store, value);

	/* Succeeded or failed in generating the overflow check. */
	return status;
}

/*
 * Emits the 64-bit arithmetic and range check for target of width bits,
 * storing the cut result through the third argument when store is nonzero.
 */
static int
irgen_overflow_core(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	const struct fe_type *target,
	unsigned bits,
	int store,
	struct fe_value *value)
{
	struct fe_value first;
	struct fe_value second;
	struct fe_value pointer;
	struct ir_operand a;
	struct ir_operand b;
	struct ir_operand negative_a;
	struct ir_operand negative_b;
	struct ir_operand magnitude_a;
	struct ir_operand magnitude_b;
	struct ir_operand negative;
	struct ir_operand magnitude;
	struct ir_operand carry;
	struct ir_operand wrapped;
	struct ir_operand same;
	struct ir_operand larger;
	struct ir_operand sum;
	struct ir_operand difference;
	struct ir_operand other;
	struct ir_operand limit;
	struct ir_operand fits;
	struct ir_operand nonzero;
	struct ir_operand is_zero;
	struct ir_operand divisor;
	struct ir_operand quotient;
	struct ir_operand unsigned_max;
	struct ir_operand high_product;
	struct ir_operand overflowed;
	enum ir_type target_type;
	uint64_t size_a;
	uint64_t size_b;
	uint64_t positive_limit;
	unsigned align;
	unsigned store_flags;
	int a_signed;
	int b_signed;
	int target_signed;
	int is_sub;
	int is_mul;
	struct ir_operand flag;
	int status;

	is_sub = (call->builtin == FE_BUILTIN_SUB_OVERFLOW || call->builtin == FE_BUILTIN_SUB_OVERFLOW_P);
	is_mul = (call->builtin == FE_BUILTIN_MUL_OVERFLOW || call->builtin == FE_BUILTIN_MUL_OVERFLOW_P);

	/* The two numbers, then the place the result goes to when storing. */
	status = fe_irgen_rvalue(gen, call->args[0], &first);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[1], &second);
	if (status != 0)
		return -1;

	memset(&pointer, 0, sizeof(pointer));
	if (store != 0) {
		status = fe_irgen_rvalue(gen, call->args[2], &pointer);
		if (status != 0)
			return -1;
	}

	atomic_open_block(gen);
	target_type = fe_type_ir(gen->ctx, target);
	align = fe_type_align(gen->ctx, target);
	a_signed = fe_type_is_signed(gen->ctx, call->args[0]->type);
	b_signed = fe_type_is_signed(gen->ctx, call->args[1]->type);
	target_signed = fe_type_is_signed(gen->ctx, target);
	a = overflow_widen(gen, &first, a_signed);
	b = overflow_widen(gen, &second, b_signed);

	/* The 64-bit result that is stored after it is cut to the type. */
	wrapped = ir_opd_imm(0);
	if (store != 0) {
		if (is_mul != 0)
			wrapped = overflow_binary(gen, IR_MUL, a, b);
		else if (is_sub != 0)
			wrapped = overflow_binary(gen, IR_SUB, a, b);
		else
			wrapped = overflow_binary(gen, IR_ADD, a, b);
	}

	/* The sign and the size of each number; the second of a subtraction is negated. */
	overflow_split(gen, a, a_signed, &negative_a, &magnitude_a);
	overflow_split(gen, b, b_signed, &negative_b, &magnitude_b);
	carry = ir_opd_imm(0);
	if (is_mul != 0) {
		/* The sign is the difference of the signs; the size is the product. */
		negative = overflow_binary(gen, IR_XOR, negative_a, negative_b);
		magnitude = overflow_binary(gen, IR_MUL, magnitude_a, magnitude_b);

		/*
		 * The product of two sizes of at most 32 bits each (2^32 - 1, or 2^31 for a signed number) is below 2^64;
		 * otherwise it overflows when the second size does not fit the quotient of the largest number by the first.
		 */
		size_a = fe_type_size(gen->ctx, call->args[0]->type, &call->loc);
		size_b = fe_type_size(gen->ctx, call->args[1]->type, &call->loc);
		if (size_a > 4 || size_b > 4) {
			if (gen->ctx->target->has_int128 != 0) {
				high_product = overflow_binary(gen, IR_MULHU, magnitude_a, magnitude_b);
				carry = overflow_compare(gen, IR_NE, high_product, ir_opd_imm(0));
			} else {
				is_zero = overflow_compare(gen, IR_EQ, magnitude_a, ir_opd_imm(0));
				divisor = overflow_binary(gen, IR_ADD, magnitude_a, is_zero);
				unsigned_max = ir_opd_imm(~(uint64_t)0);
				quotient = overflow_binary(gen, IR_UDIV, unsigned_max, divisor);
				carry = overflow_compare(gen, IR_UGT, magnitude_b, quotient);
			}
		}
	} else {
		if (is_sub != 0)
			negative_b = overflow_binary(gen, IR_XOR, negative_b, ir_opd_imm(1));

		/* Equal signs add the sizes, and a carry out of 64 bits is an overflow. */
		sum = overflow_binary(gen, IR_ADD, magnitude_a, magnitude_b);
		same = overflow_compare(gen, IR_EQ, negative_a, negative_b);
		carry = overflow_compare(gen, IR_ULT, sum, magnitude_a);
		carry = overflow_binary(gen, IR_AND, carry, same);

		/* Different signs subtract the smaller size from the larger, and the larger one's sign wins. */
		larger = overflow_compare(gen, IR_UGE, magnitude_a, magnitude_b);
		difference = overflow_binary(gen, IR_SUB, magnitude_a, magnitude_b);
		other = overflow_binary(gen, IR_SUB, magnitude_b, magnitude_a);
		difference = overflow_select(gen, larger, difference, other);
		other = overflow_select(gen, larger, negative_a, negative_b);

		/* Equal signs keep the sign and the sum; different signs take the difference and the sign of the larger. */
		magnitude = overflow_select(gen, same, sum, difference);
		negative = overflow_select(gen, same, negative_a, other);
	}

	/* The range of the type: a signed one reaches 2^(N-1) below zero and 2^(N-1)-1 above, an unsigned one 2^N-1 above and nothing below. */
	if (target_signed != 0) {
		if (bits == 64)
			positive_limit = ((uint64_t)1 << 63) - 1;
		else
			positive_limit = ((uint64_t)1 << (bits - 1)) - 1;

		limit = overflow_binary(gen, IR_ADD, ir_opd_imm(positive_limit), negative);
		fits = overflow_compare(gen, IR_ULE, magnitude, limit);
	} else {
		unsigned_max = ir_opd_imm(~(uint64_t)0);
		if (bits < 64)
			unsigned_max = ir_opd_imm(((uint64_t)1 << bits) - 1);

		fits = overflow_compare(gen, IR_ULE, magnitude, unsigned_max);
		nonzero = overflow_compare(gen, IR_NE, magnitude, ir_opd_imm(0));
		nonzero = overflow_binary(gen, IR_AND, nonzero, negative);
		nonzero = overflow_binary(gen, IR_XOR, nonzero, ir_opd_imm(1));
		fits = overflow_binary(gen, IR_AND, fits, nonzero);
	}

	/* The result overflowed when it does not fit or when the size itself overflowed. */
	overflowed = overflow_binary(gen, IR_XOR, fits, ir_opd_imm(1));
	overflowed = overflow_binary(gen, IR_OR, overflowed, carry);

	/* The cut result is stored when requested; a store to a volatile object is kept as it is. */
	if (store != 0) {
		store_flags = 0;
		if ((call->args[2]->type->base->quals & FE_QUAL_VOLATILE) != 0)
			store_flags = IR_FLAG_VOLATILE;

		wrapped = overflow_cut(gen, wrapped, target_type);
		ir_emit_store(&gen->builder, target_type, pointer.operand, 0, wrapped, align, store_flags);
	}

	/* The answer is a _Bool: one byte holding 0 or 1. */
	flag = overflow_cut(gen, overflowed, IR_I8);
	atomic_set_scalar(value, IR_I8, flag);

	/* Succeeded: the answer. */
	return 0;
}

/*
 * Types __zcc_complex(re, im): the complex number re + im * i.
 *
 * Both arguments are real numbers.  An integer counts as double, and the two
 * parts are converted to the common real type of the two arguments, which
 * the complex type of the result is named after.  The call is a constant
 * expression when both arguments are, which is how the front end writes the
 * imaginary unit of <complex.h>.
 *
 * Values referenced: [C99] 6.2.5 paragraphs 11 to 13, 7.3.1 paragraph 4
 * (the macro I has the value of the imaginary unit).
 */
static struct fe_expr *
builtin_complex(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	const struct fe_type *real_type;
	const struct fe_type *imag_type;
	const struct fe_type *part;
	unsigned index;
	int is_valid;
	int is_integer;

	/* Each argument is a real number: an integer or a real floating type. */
	for (index = 0;
	     index < 2;
	     index++) {
		is_valid = fe_type_is_arithmetic(call->args[index]->type);
		if (is_valid == 0) {
			zc_error(ctx->diag, &call->args[index]->loc, "the argument of '%s' is not a real number", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* An integer argument counts as double. */
	real_type = call->args[0]->type;
	is_integer = fe_type_is_integer(real_type);
	if (is_integer != 0)
		real_type = ctx->basic[FE_TY_DOUBLE];

	imag_type = call->args[1]->type;
	is_integer = fe_type_is_integer(imag_type);
	if (is_integer != 0)
		imag_type = ctx->basic[FE_TY_DOUBLE];

	/* The common real type names the complex type of the result. */
	part = fe_type_usual_arith(ctx, real_type, imag_type);
	call->args[0] = fe_sema_convert(ctx, call->args[0], part);
	call->args[1] = fe_sema_convert(ctx, call->args[1], part);
	call->type = ctx->basic[FE_TY_COMPLEX_DOUBLE];
	if (part->kind == FE_TY_FLOAT)
		call->type = ctx->basic[FE_TY_COMPLEX_FLOAT];
	else if (part->kind == FE_TY_LDOUBLE)
		call->type = ctx->basic[FE_TY_COMPLEX_LDOUBLE];

	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Generates __zcc_complex: the real part and the imaginary part are stored
 * one after the other into a temporary, whose address is the value.
 */
static int
irgen_complex(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value real_value;
	struct fe_value imag_value;
	struct ir_block *block;
	const struct fe_type *part;
	enum ir_type part_ir;
	uint64_t part_size;
	uint64_t size;
	unsigned align;
	unsigned imag_align;
	uint32_t slot;
	ir_vreg address;
	int status;

	/* The real part is evaluated first. */
	status = fe_irgen_rvalue(gen, call->args[0], &real_value);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[1], &imag_value);
	if (status != 0)
		return -1;

	if (gen->builder.block == NULL) {
		block = ir_block_new(gen->func);
		ir_builder_set_block(&gen->builder, block);
	}

	/* The temporary has the size and alignment of the complex type. */
	part = fe_type_complex_part(gen->ctx, call->type);
	part_ir = fe_type_ir(gen->ctx, part);
	part_size = fe_type_size(gen->ctx, part, &call->loc);
	size = fe_type_size(gen->ctx, call->type, &call->loc);
	align = fe_type_align(gen->ctx, call->type);
	slot = ir_slot_new(gen->func, size, align, NULL);
	ir_slot_at(gen->func, slot)->scope = gen->builder.scope;
	address = ir_emit_slotaddr(&gen->builder, slot);

	/* The imaginary part is known to be aligned as far as its offset allows. */
	imag_align = align;
	while (imag_align > 1 && (part_size % imag_align) != 0)
		imag_align = imag_align / 2;

	/* The real part is the first element of the pair, the imaginary part the second. */
	ir_emit_store(&gen->builder, part_ir, ir_opd_vreg(address), 0, real_value.operand, align, 0);
	ir_emit_store(&gen->builder, part_ir, ir_opd_vreg(address), (int64_t)part_size, imag_value.operand, imag_align, 0);

	/* The value is the address of the temporary. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_VALUE_ADDRESS;
	value->type = IR_BLK;
	value->operand = ir_opd_vreg(address);
	value->align = align;

	/* Succeeded: the address of the complex value. */
	return 0;
}

/*
 * Swaps the low bytes bytes of operand in ir_type and returns the merged result.
 */
static struct ir_operand
bswap_operand(
	struct fe_irgen *gen,
	enum ir_type ir_type,
	struct ir_operand operand,
	unsigned bytes)
{
	struct ir_operand part;
	struct ir_operand merged;
	ir_vreg vreg;
	unsigned index;
	unsigned target;

	merged = ir_opd_imm(0);

	/* Each byte goes to the mirrored place. */
	for (index = 0;
	     index < bytes;
	     index++) {
		part = operand;
		if (index != 0) {
			vreg = ir_emit_binary(&gen->builder, IR_LSHR, ir_type, part, ir_opd_imm(8 * index));
			part = ir_opd_vreg(vreg);
		}

		vreg = ir_emit_binary(&gen->builder, IR_AND, ir_type, part, ir_opd_imm(0xff));
		part = ir_opd_vreg(vreg);
		target = bytes - 1 - index;
		if (target != 0) {
			vreg = ir_emit_binary(&gen->builder, IR_SHL, ir_type, part, ir_opd_imm(8 * target));
			part = ir_opd_vreg(vreg);
		}

		/* The first byte starts the result and the others are merged into it. */
		if (index == 0) {
			merged = part;
		} else {
			vreg = ir_emit_binary(&gen->builder, IR_OR, ir_type, merged, part);
			merged = ir_opd_vreg(vreg);
		}
	}

	/* Succeeded: the byte-swapped value. */
	return merged;
}

/*
 * Generates a byte swap of bytes bytes: each byte is taken out of its place
 * with a shift and a mask, moved to the mirrored place and merged.
 */
static int
irgen_bswap(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	unsigned bytes,
	struct fe_value *value)
{
	struct fe_value argument;
	struct ir_block *block;
	struct ir_operand merged;
	enum ir_type ir_type;
	int status;

	/* The argument was converted to the unsigned type of the swap. */
	status = fe_irgen_rvalue(gen, call->args[0], &argument);
	if (status != 0)
		return -1;

	if (gen->builder.block == NULL) {
		block = ir_block_new(gen->func);
		ir_builder_set_block(&gen->builder, block);
	}

	ir_type = fe_type_ir(gen->ctx, call->type);
	merged = bswap_operand(gen, ir_type, argument.operand, bytes);

	memset(value, 0, sizeof(*value));
	value->kind = FE_VALUE_SCALAR;
	value->type = ir_type;
	value->operand = merged;

	/* Succeeded: the swapped value. */
	return 0;
}

/*
 * Returns the unsigned integer type of width 8, 16, 32 or 64 bits.
 */
static const struct fe_type *
fixed_unsigned_type(
	struct fe_ctx *ctx,
	unsigned width)
{
	/* Chooses the fixed-width unsigned type for the target's integer sizes. */
	if (width == 8)
		return ctx->basic[FE_TY_UCHAR];

	if (width == 16)
		return ctx->basic[FE_TY_USHORT];

	if (width == 32)
		return ctx->basic[FE_TY_UINT];

	if (ctx->target->size[ZC_CT_LONG] == 8)
		return ctx->basic[FE_TY_ULONG];

	return ctx->basic[FE_TY_ULLONG];
}

/*
 * Returns the constant-node suffix kind matching fixed_unsigned_type(width).
 */
static enum fe_int_const_type
fixed_unsigned_const_type(
	const struct fe_ctx *ctx,
	unsigned width)
{
	if (width == 32)
		return FE_ICT_UINT;

	if (width == 64) {
		if (ctx->target->size[ZC_CT_LONG] == 8)
			return FE_ICT_ULONG;

		return FE_ICT_ULLONG;
	}

	return FE_ICT_INT;
}

/*
 * Types __builtin_rotateleft{8,16,32,64} and __builtin_rotateright{8,16,32,64}
 * and folds constant arguments.
 */
static struct fe_expr *
builtin_rotate(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	unsigned width,
	int is_left)
{
	const struct fe_type *type;
	struct fe_expr *converted;
	struct fe_expr *node;
	uint64_t folded;
	int is_folded;

	/* Both the value and the shift count convert to the unsigned type of width. */
	type = fixed_unsigned_type(ctx, width);
	converted = convert_integer_argument(ctx, call, 0, type);
	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->args[0] = converted;

	converted = convert_integer_argument(ctx, call, 1, type);
	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->args[1] = converted;
	call->type = type;
	call->is_lvalue = 0;

	/* Folds constant operands into an integer constant expression. */
	is_folded = rotate_fold(ctx, call, width, is_left, &folded);
	if (is_folded != 0) {
		call->kind = FE_E_INT;
		call->int_type = fixed_unsigned_const_type(ctx, width);
		call->int_value = folded;
		call->args = NULL;
		call->arg_count = 0;
	}

	/* Succeeded: the typed call, or the folded constant. */
	return call;
}

/*
 * Folds a rotate builtin whose arguments are constants: 1 with *folded, else 0.
 */
static int
rotate_fold(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	unsigned width,
	int is_left,
	uint64_t *folded)
{
	struct fe_const first_const;
	struct fe_const second_const;
	uint64_t mask;
	uint64_t x;
	unsigned count;
	int is_constant;
	int status;

	/* Only constant operands fold. */
	is_constant = fe_const_probe(ctx, call->args[0]);
	if (is_constant == 0)
		return 0;

	is_constant = fe_const_probe(ctx, call->args[1]);
	if (is_constant == 0)
		return 0;

	status = fe_const_eval(ctx, call->args[0], FE_CONST_INTEGRAL, &first_const);
	if (status != 1 || first_const.kind != FE_CONST_INT)
		return 0;

	status = fe_const_eval(ctx, call->args[1], FE_CONST_INTEGRAL, &second_const);
	if (status != 1 || second_const.kind != FE_CONST_INT)
		return 0;

	/* Masks the value to width and the shift count to width - 1. */
	mask = ~(uint64_t)0;
	if (width < 64)
		mask = ((uint64_t)1 << width) - 1;

	x = first_const.bits & mask;
	count = (unsigned)(second_const.bits & (width - 1));
	if (count == 0) {
		*folded = x;
		return 1;
	}

	if (is_left != 0)
		*folded = ((x << count) | (x >> (width - count))) & mask;
	else
		*folded = ((x >> count) | (x << (width - count))) & mask;

	/* Succeeded: the rotated constant. */
	return 1;
}

/*
 * Generates a bit rotation of width bits in 32-bit or 64-bit IR registers.
 */
static int
irgen_rotate(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	unsigned width,
	int is_left,
	struct fe_value *value)
{
	struct fe_value val;
	struct fe_value amt;
	struct ir_operand x;
	struct ir_operand n;
	struct ir_operand count;
	struct ir_operand other;
	struct ir_operand part1;
	struct ir_operand part2;
	struct ir_operand result;
	enum ir_type target_type;
	enum ir_type work_type;
	ir_vreg vreg;
	unsigned mask;
	int status;

	/* Evaluates the value and the shift count in order. */
	status = fe_irgen_rvalue(gen, call->args[0], &val);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[1], &amt);
	if (status != 0)
		return -1;

	atomic_open_block(gen);
	target_type = fe_type_ir(gen->ctx, call->type);
	work_type = (width == 64) ? IR_I64 : IR_I32;
	mask = width - 1;

	/* Narrower widths compute in I32 and truncate at the end. */
	x = val.operand;
	n = amt.operand;
	if (width < 32) {
		if (x.kind == IR_OPD_IMM) {
			x = ir_opd_imm(x.u.imm & (((uint64_t)1 << width) - 1));
		} else {
			vreg = ir_emit_convert(&gen->builder, IR_ZEXT, IR_I32, target_type, x);
			x = ir_opd_vreg(vreg);
		}

		if (n.kind == IR_OPD_IMM) {
			n = ir_opd_imm(n.u.imm & mask);
		} else {
			vreg = ir_emit_convert(&gen->builder, IR_ZEXT, IR_I32, target_type, n);
			n = ir_opd_vreg(vreg);
		}
	}

	if (x.kind != IR_OPD_VREG) {
		vreg = ir_emit_copy(&gen->builder, work_type, x);
		x = ir_opd_vreg(vreg);
	}

	/* Both shift counts stay in [0, width - 1] via (-n) & (width - 1). */
	if (n.kind == IR_OPD_IMM) {
		count = ir_opd_imm(n.u.imm & mask);
		other = ir_opd_imm((0U - (unsigned)count.u.imm) & mask);
	} else {
		count = bits_binary(gen, IR_AND, work_type, n, ir_opd_imm(mask));
		vreg = ir_emit_unary(&gen->builder, IR_NEG, work_type, count);
		other = bits_binary(gen, IR_AND, work_type, ir_opd_vreg(vreg), ir_opd_imm(mask));
	}

	if (is_left != 0) {
		part1 = bits_binary(gen, IR_SHL, work_type, x, count);
		part2 = bits_binary(gen, IR_LSHR, work_type, x, other);
	} else {
		part1 = bits_binary(gen, IR_LSHR, work_type, x, count);
		part2 = bits_binary(gen, IR_SHL, work_type, x, other);
	}

	result = bits_binary(gen, IR_OR, work_type, part1, part2);
	if (width < 32) {
		vreg = ir_emit_convert(&gen->builder, IR_TRUNC, target_type, IR_I32, result);
		result = ir_opd_vreg(vreg);
	}

	atomic_set_scalar(value, target_type, result);

	/* Succeeded: the rotated value. */
	return 0;
}

/*
 * Types __builtin_bitreverse{8,16,32,64} and folds constant arguments.
 */
static struct fe_expr *
builtin_bitreverse(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	unsigned width)
{
	const struct fe_type *type;
	struct fe_expr *converted;
	struct fe_expr *node;
	uint64_t folded;
	int is_folded;

	/* Converts the operand to the unsigned type of width. */
	type = fixed_unsigned_type(ctx, width);
	converted = convert_integer_argument(ctx, call, 0, type);
	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->args[0] = converted;
	call->type = type;
	call->is_lvalue = 0;

	/* Folds a constant operand into an integer constant expression. */
	is_folded = bitreverse_fold(ctx, call, width, &folded);
	if (is_folded != 0) {
		call->kind = FE_E_INT;
		call->int_type = fixed_unsigned_const_type(ctx, width);
		call->int_value = folded;
		call->args = NULL;
		call->arg_count = 0;
	}

	/* Succeeded: the typed call, or the folded constant. */
	return call;
}

/*
 * Folds a bitreverse builtin whose argument is a constant: 1 with *folded, else 0.
 */
static int
bitreverse_fold(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	unsigned width,
	uint64_t *folded)
{
	struct fe_const constant;
	uint64_t x;
	uint64_t reversed;
	unsigned bit;
	int is_constant;
	int status;

	/* Only an integer constant is folded. */
	is_constant = fe_const_probe(ctx, call->args[0]);
	if (is_constant == 0)
		return 0;

	status = fe_const_eval(ctx, call->args[0], FE_CONST_INTEGRAL, &constant);
	if (status != 1 || constant.kind != FE_CONST_INT)
		return 0;

	/* Reverses each of the width bits. */
	x = constant.bits;
	reversed = 0;
	for (bit = 0;
	     bit < width;
	     bit++) {
		if (((x >> bit) & 1U) != 0)
			reversed |= (uint64_t)1 << (width - 1 - bit);
	}

	*folded = reversed;

	/* Succeeded: the bit-reversed constant. */
	return 1;
}

/*
 * Generates __builtin_bitreverse{8,16,32,64} by swapping 1, 2 and 4-bit
 * pairs within each byte and then mirroring the bytes.
 */
static int
irgen_bitreverse(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	unsigned width,
	struct fe_value *value)
{
	struct fe_value argument;
	struct ir_operand x;
	struct ir_operand left;
	struct ir_operand right;
	enum ir_type target_type;
	enum ir_type work_type;
	uint64_t m1;
	uint64_t m2;
	uint64_t m4;
	ir_vreg vreg;
	int status;

	status = fe_irgen_rvalue(gen, call->args[0], &argument);
	if (status != 0)
		return -1;

	atomic_open_block(gen);
	target_type = fe_type_ir(gen->ctx, call->type);
	work_type = (width == 64) ? IR_I64 : IR_I32;

	/* Narrower widths are widened to I32 and truncated after reversal. */
	x = argument.operand;
	if (width < 32) {
		if (x.kind == IR_OPD_IMM) {
			x = ir_opd_imm(x.u.imm & (((uint64_t)1 << width) - 1));
		} else {
			vreg = ir_emit_convert(&gen->builder, IR_ZEXT, IR_I32, target_type, x);
			x = ir_opd_vreg(vreg);
		}
	}

	if (x.kind != IR_OPD_VREG) {
		vreg = ir_emit_copy(&gen->builder, work_type, x);
		x = ir_opd_vreg(vreg);
	}

	m1 = 0x55555555UL;
	m2 = 0x33333333UL;
	m4 = 0x0f0f0f0fUL;
	if (work_type == IR_I64) {
		m1 = ((uint64_t)0x55555555UL << 32) | 0x55555555UL;
		m2 = ((uint64_t)0x33333333UL << 32) | 0x33333333UL;
		m4 = ((uint64_t)0x0f0f0f0fUL << 32) | 0x0f0f0f0fUL;
	}

	/* Swaps adjacent 1-bit, 2-bit and 4-bit groups within every byte. */
	right = bits_binary(gen, IR_LSHR, work_type, x, ir_opd_imm(1));
	right = bits_binary(gen, IR_AND, work_type, right, ir_opd_imm(m1));
	left = bits_binary(gen, IR_AND, work_type, x, ir_opd_imm(m1));
	left = bits_binary(gen, IR_SHL, work_type, left, ir_opd_imm(1));
	x = bits_binary(gen, IR_OR, work_type, right, left);

	right = bits_binary(gen, IR_LSHR, work_type, x, ir_opd_imm(2));
	right = bits_binary(gen, IR_AND, work_type, right, ir_opd_imm(m2));
	left = bits_binary(gen, IR_AND, work_type, x, ir_opd_imm(m2));
	left = bits_binary(gen, IR_SHL, work_type, left, ir_opd_imm(2));
	x = bits_binary(gen, IR_OR, work_type, right, left);

	right = bits_binary(gen, IR_LSHR, work_type, x, ir_opd_imm(4));
	right = bits_binary(gen, IR_AND, work_type, right, ir_opd_imm(m4));
	left = bits_binary(gen, IR_AND, work_type, x, ir_opd_imm(m4));
	left = bits_binary(gen, IR_SHL, work_type, left, ir_opd_imm(4));
	x = bits_binary(gen, IR_OR, work_type, right, left);

	/* Mirrors the bytes for widths wider than one byte. */
	if (width > 8)
		x = bswap_operand(gen, work_type, x, width / 8);

	if (width < 32) {
		vreg = ir_emit_convert(&gen->builder, IR_TRUNC, target_type, IR_I32, x);
		x = ir_opd_vreg(vreg);
	}

	atomic_set_scalar(value, target_type, x);

	/* Succeeded: the bit-reversed value. */
	return 0;
}

/*
 * Types __builtin_clz, __builtin_ctz, __builtin_popcount, __builtin_parity and __builtin_ffs, each with the L and LL forms.
 *
 * The argument is converted to the unsigned type of the form (the int type of
 * the form for ffs) and the result is an int.  A call whose argument is a
 * constant is folded to an int constant, except clz and ctz of zero, which
 * have no value and are left to run time.
 */
static struct fe_expr *
builtin_bits(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	static const enum fe_type_kind unsigned_kinds[3] = { FE_TY_UINT, FE_TY_ULONG, FE_TY_ULLONG };
	static const enum fe_type_kind signed_kinds[3] = { FE_TY_INT, FE_TY_LONG, FE_TY_LLONG };
	struct fe_expr *converted;
	struct fe_expr *node;
	const struct fe_type *type;
	uint64_t folded;
	unsigned offset;
	unsigned family;
	unsigned size;
	int is_folded;

	/* The builtins of one family are three in a row: plain, L and LL. */
	offset = (unsigned)call->builtin - (unsigned)FE_BUILTIN_CLZ;
	family = offset / 3;
	size = offset % 3;

	/* The argument is converted to the type of the form. */
	if (family == 4)
		type = ctx->basic[signed_kinds[size]];
	else
		type = ctx->basic[unsigned_kinds[size]];

	converted = convert_integer_argument(ctx, call, 0, type);
	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The count is an int. */
	call->args[0] = converted;
	call->type = ctx->basic[FE_TY_INT];
	call->is_lvalue = 0;

	/* A constant argument gives a constant, which an array size or an enumerator may use. */
	is_folded = bits_fold(ctx, call, &folded);
	if (is_folded != 0) {
		call->kind = FE_E_INT;
		call->int_type = FE_ICT_INT;
		call->int_value = folded;
		call->args = NULL;
		call->arg_count = 0;
	}

	/* Succeeded: the typed call, or the constant. */
	return call;
}

/*
 * Types __builtin_clrsb, __builtin_clrsbl and __builtin_clrsbll and folds
 * constant arguments.
 */
static struct fe_expr *
builtin_clrsb(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	const struct fe_type *type;
	struct fe_expr *converted;
	struct fe_expr *node;
	uint64_t folded;
	int is_folded;

	/* Converts the operand to int, long or long long according to the suffix. */
	if (call->builtin == FE_BUILTIN_CLRSBLL)
		type = ctx->basic[FE_TY_LLONG];
	else if (call->builtin == FE_BUILTIN_CLRSBL)
		type = ctx->basic[FE_TY_LONG];
	else
		type = ctx->basic[FE_TY_INT];

	converted = convert_integer_argument(ctx, call, 0, type);
	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->args[0] = converted;
	call->type = ctx->basic[FE_TY_INT];
	call->is_lvalue = 0;

	/* Folds a constant operand into an int constant expression. */
	is_folded = clrsb_fold(ctx, call, &folded);
	if (is_folded != 0) {
		call->kind = FE_E_INT;
		call->int_type = FE_ICT_INT;
		call->int_value = folded;
		call->args = NULL;
		call->arg_count = 0;
	}

	/* Succeeded: the typed call, or the folded constant. */
	return call;
}

/*
 * Folds __builtin_clrsb{,l,ll} whose argument is a constant: 1 with *folded,
 * else 0.
 */
static int
clrsb_fold(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	uint64_t *folded)
{
	struct fe_const constant;
	enum zc_ctype ctype;
	uint64_t x;
	uint64_t y;
	uint64_t z;
	unsigned width;
	unsigned bit;
	unsigned count;
	int is_constant;
	int status;

	/* Only an integer constant is folded. */
	is_constant = fe_const_probe(ctx, call->args[0]);
	if (is_constant == 0)
		return 0;

	status = fe_const_eval(ctx, call->args[0], FE_CONST_INTEGRAL, &constant);
	if (status != 1 || constant.kind != FE_CONST_INT)
		return 0;

	ctype = ZC_CT_INT;
	if (call->builtin == FE_BUILTIN_CLRSBL)
		ctype = ZC_CT_LONG;
	else if (call->builtin == FE_BUILTIN_CLRSBLL)
		ctype = ZC_CT_LONG_LONG;

	width = (unsigned)ctx->target->size[ctype] * 8;
	x = constant.bits;
	if (width < 64)
		x &= ((uint64_t)1 << width) - 1;

	/* Flips negative values so every redundant sign bit becomes a leading zero, then counts clz((y << 1) | 1). */
	y = x;
	if (((x >> (width - 1)) & 1U) != 0)
		y = ~x;

	if (width < 64)
		y &= ((uint64_t)1 << width) - 1;

	z = ((y << 1) | 1U);
	if (width < 64)
		z &= ((uint64_t)1 << width) - 1;

	count = 0;
	for (bit = width;
	     bit > 0 && ((z >> (bit - 1)) & 1U) == 0;
	     bit--)
		count++;

	*folded = count;

	/* Succeeded: the redundant sign-bit count. */
	return 1;
}

/*
 * Folds a bit builtin whose argument is a constant: 1 and the value in *folded, or 0 when the call stays.
 */
static int
bits_fold(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	uint64_t *folded)
{
	static const enum zc_ctype ctypes[3] = { ZC_CT_INT, ZC_CT_LONG, ZC_CT_LONG_LONG };
	struct fe_const constant;
	uint64_t x;
	unsigned offset;
	unsigned family;
	unsigned width;
	unsigned bit;
	unsigned count;
	int is_constant;
	int status;

	/* Only an integer constant is folded. */
	is_constant = fe_const_probe(ctx, call->args[0]);
	if (is_constant == 0)
		return 0;

	status = fe_const_eval(ctx, call->args[0], FE_CONST_INTEGRAL, &constant);
	if (status != 1 || constant.kind != FE_CONST_INT)
		return 0;

	/* The value is cut to the width of the type. */
	offset = (unsigned)call->builtin - (unsigned)FE_BUILTIN_CLZ;
	family = offset / 3;
	width = (unsigned)ctx->target->size[ctypes[offset % 3]] * 8;
	x = constant.bits;
	if (width < 64)
		x &= ((uint64_t)1 << width) - 1;

	/* The count of leading and trailing zeros of zero has no value. */
	if (x == 0 && (family == 0 || family == 1))
		return 0;

	/* Counts the bits that matter. */
	count = 0;
	switch (family) {
	case 0:
		for (bit = width; bit > 0 && ((x >> (bit - 1)) & 1) == 0; bit--)
			count++;

		break;

	case 1:
		for (bit = 0; bit < width && ((x >> bit) & 1) == 0; bit++)
			count++;

		break;

	case 2:
	case 3:
		for (bit = 0; bit < width; bit++)
			count += (unsigned)((x >> bit) & 1);

		if (family == 3)
			count &= 1;

		break;

	default:
		/* The place of the lowest set bit, counted from one; zero for zero. */
		if (x != 0) {
			for (bit = 0; ((x >> bit) & 1) == 0; bit++)
				;

			count = bit + 1;
		}

		break;
	}

	/* Succeeded: the folded count. */
	*folded = count;
	return 1;
}

/*
 * Finds the entry of the library table that a builtin calls, or NULL.
 */
static const struct library_entry *
library_find(
	enum fe_builtin builtin)
{
	size_t count;
	size_t index;

	/* Compares the builtin with each entry. */
	count = sizeof(library_table) / sizeof(library_table[0]);
	for (index = 0; index < count; index++) {
		if (library_table[index].builtin == builtin)
			return &library_table[index];
	}

	/* The builtin is not a function of the library. */
	return NULL;
}

/*
 * Returns nonzero when an object of the unit has the symbol name of a function of the library, which then cannot be called by that name.
 *
 * Every identifier with linkage counts wherever it is declared, and so does
 * a symbol of the module, such as one an asm label named.  A local object
 * without linkage has a symbol name of its own and does not count.  The
 * functions are generated after the whole unit is read, so there a
 * declaration after the call counts too.
 */
static int
library_name_is_object(
	struct fe_ctx *ctx,
	const char *name)
{
	const struct fe_symbol *entity;
	uint32_t number;
	size_t index;

	/* An identifier with linkage of the name, declared in any scope. */
	entity = fe_scope_entity(ctx, name);
	if (entity != NULL && entity->kind != FE_SYM_FUNCTION)
		return 1;

	/* An object that an asm label gave the name. */
	for (index = 0; index < ctx->file_symbols.count; index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		if (entity->kind == FE_SYM_OBJECT && entity->asm_name != NULL && strcmp(entity->asm_name, name) == 0)
			return 1;
	}

	/* An object symbol the module already holds, such as a runtime function's name an object took. */
	number = ir_symbol_find(ctx->module, name);
	if (number != IR_NONE && ir_symbol_at(ctx->module, number)->kind != IR_SYM_FUNCTION)
		return 1;

	/* No object has the name. */
	return 0;
}

/*
 * Makes the type of a kind of the library table.
 */
static const struct fe_type *
library_type(
	struct fe_ctx *ctx,
	enum library_kind kind)
{
	const struct fe_type *base;

	/* Void and the integers. */
	if (kind == LIBRARY_VOID)
		return ctx->basic[FE_TY_VOID];

	if (kind == LIBRARY_SIZE)
		return ctx->size_type;

	if (kind == LIBRARY_INT)
		return ctx->basic[FE_TY_INT];

	if (kind == LIBRARY_LONG)
		return ctx->basic[FE_TY_LONG];

	if (kind == LIBRARY_LLONG)
		return ctx->basic[FE_TY_LLONG];

	/* Target va_list decays from array to pointer when used as a parameter type. */
	if (kind == LIBRARY_VA_LIST) {
		if (ctx->va_list_type->kind == FE_TY_ARRAY)
			return fe_type_pointer(ctx, ctx->va_list_type->base);

		return ctx->va_list_type;
	}

	/* A pointer to void or to char, with const for the kinds that say so. */
	base = ctx->basic[FE_TY_CHAR];
	if (kind == LIBRARY_VOID_POINTER || kind == LIBRARY_CONST_VOID_POINTER)
		base = ctx->basic[FE_TY_VOID];

	if (kind == LIBRARY_CONST_VOID_POINTER || kind == LIBRARY_CONST_CHAR_POINTER)
		base = fe_type_qualified(ctx, base, FE_QUAL_CONST);

	return fe_type_pointer(ctx, base);
}

/*
 * Returns the first parameter type of fprintf from a visible declaration,
 * or NULL when no prototyped declaration is visible.
 */
static const struct fe_type *
library_fprintf_file_type(
	struct fe_ctx *ctx)
{
	const struct fe_symbol *symbol;

	symbol = fe_scope_lookup(ctx, "fprintf");
	if (symbol == NULL)
		return NULL;

	if (symbol->entity != NULL)
		symbol = symbol->entity;

	if (symbol->kind != FE_SYM_FUNCTION || symbol->type == NULL || symbol->type->kind != FE_TY_FUNCTION)
		return NULL;

	if (symbol->type->func == NULL || symbol->type->func->prototyped == 0 || symbol->type->func->param_count < 1)
		return NULL;

	/* Succeeded: the declared FILE * parameter type. */
	return symbol->type->func->params[0].type;
}

/*
 * Folds __builtin_abs, __builtin_labs and __builtin_llabs when the argument
 * is a constant that is not the minimum signed value of its type: 1 if folded.
 */
static int
library_fold_abs(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_const constant;
	enum zc_ctype ctype;
	uint64_t val;
	uint64_t min_val;
	uint64_t folded;
	unsigned width;
	int is_constant;
	int status;

	if (call->builtin != FE_BUILTIN_ABS &&
	    call->builtin != FE_BUILTIN_LABS &&
	    call->builtin != FE_BUILTIN_LLABS)
		return 0;

	is_constant = fe_const_probe(ctx, call->args[0]);
	if (is_constant == 0)
		return 0;

	status = fe_const_eval(ctx, call->args[0], FE_CONST_INTEGRAL, &constant);
	if (status != 1 || constant.kind != FE_CONST_INT)
		return 0;

	ctype = ZC_CT_INT;
	if (call->builtin == FE_BUILTIN_LABS)
		ctype = ZC_CT_LONG;
	else if (call->builtin == FE_BUILTIN_LLABS)
		ctype = ZC_CT_LONG_LONG;

	width = (unsigned)ctx->target->size[ctype] * 8;
	val = constant.bits;
	min_val = (width == 64) ? ((uint64_t)1 << 63) : (uint64_t)(~((uint64_t)0) << (width - 1));
	if (val == min_val)
		return 0;

	folded = val;
	if ((val >> 63) != 0)
		folded = (uint64_t)0 - val;

	call->kind = FE_E_INT;
	call->int_type = FE_ICT_INT;
	if (call->builtin == FE_BUILTIN_LABS)
		call->int_type = FE_ICT_LONG;
	else if (call->builtin == FE_BUILTIN_LLABS)
		call->int_type = FE_ICT_ULLONG;

	call->int_value = folded;
	call->args = NULL;
	call->arg_count = 0;

	/* Succeeded: the folded constant. */
	return 1;
}

/*
 * Types a builtin that stands for a library function.
 *
 * Each argument is converted as the prototype of the function says, so the
 * call needs no declaration and gives the type of the function's result,
 * except __builtin_fprintf which requires a visible declaration of fprintf.
 */
static struct fe_expr *
builtin_library(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	const struct library_entry *entry;
	const struct fe_type *expected;
	const struct fe_type *promoted;
	const struct fe_type *file_type;
	struct fe_expr *converted;
	struct fe_expr *node;
	unsigned index;
	int failed;

	entry = library_find(call->builtin);
	if (entry == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The name of the function is the symbol of the call, so an object of that name in the unit cannot be called. */
	if (library_name_is_object(ctx, entry->name) != 0) {
		zc_error(ctx->diag, &call->loc, "'%s' is not a function", entry->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* __builtin_fprintf requires a visible declaration for the FILE * parameter. */
	file_type = NULL;
	if (call->builtin == FE_BUILTIN_FPRINTF) {
		file_type = library_fprintf_file_type(ctx);
		if (file_type == NULL) {
			zc_error(ctx->diag, &call->loc, "unsupported builtin '%s'", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* Converts the fixed arguments, then applies default promotions to any variadic arguments. */
	failed = 0;
	for (index = 0;
	     index < call->arg_count && index < entry->arg_count;
	     index++) {
		if (entry->arguments[index] == LIBRARY_FPRINTF_FILE)
			expected = file_type;
		else
			expected = library_type(ctx, entry->arguments[index]);

		converted = fe_sema_assign_convert(ctx, call->args[index], expected, "argument");
		if (is_failed_operand(ctx, converted) != 0)
			failed = 1;

		call->args[index] = converted;
	}

	for (;
	     index < call->arg_count;
	     index++) {
		if (call->args[index]->type->kind == FE_TY_VOID) {
			zc_error(ctx->diag, &call->args[index]->loc, "invalid use of void expression");
			failed = 1;
			continue;
		}

		if (fe_type_is_complete(call->args[index]->type) == 0) {
			zc_error(ctx->diag, &call->args[index]->loc, "argument has incomplete type");
			failed = 1;
			continue;
		}

		if (call->args[index]->is_bitfield != 0 &&
		    call->args[index]->member != NULL &&
		    call->args[index]->member->bit_width < ctx->target->size[ZC_CT_INT] * 8)
			promoted = ctx->basic[FE_TY_INT];
		else
			promoted = fe_type_default_arg(ctx, call->args[index]->type);

		call->args[index] = fe_sema_convert(ctx, call->args[index], promoted);
	}

	if (failed != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The call has the type of the result of the function. */
	call->type = library_type(ctx, entry->result);
	call->is_lvalue = 0;
	library_fold_abs(ctx, call);

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Returns the extension an argument or a result of this type gets when it is narrower than a register: the sign for a signed integer, zeros for an unsigned one.
 */
static enum ir_ext
library_ext(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	enum ir_type ir_type;
	int is_integer;
	int is_signed;

	/* Only an integer narrower than 64 bits is widened. */
	is_integer = fe_type_is_integer(type);
	if (is_integer == 0)
		return IR_EXT_NONE;

	ir_type = fe_type_ir(ctx, type);
	if (ir_type != IR_I8 && ir_type != IR_I16 && ir_type != IR_I32)
		return IR_EXT_NONE;

	/* The sign of the type says which. */
	is_signed = fe_type_is_signed(ctx, type);
	if (is_signed != 0)
		return IR_EXT_SIGN;

	return IR_EXT_ZERO;
}

/*
 * Emits a binary operation and returns its result as an operand.
 */
static struct ir_operand
bits_binary(
	struct fe_irgen *gen,
	enum ir_op op,
	enum ir_type type,
	struct ir_operand left,
	struct ir_operand right)
{
	ir_vreg vreg;

	vreg = ir_emit_binary(&gen->builder, op, type, left, right);
	return ir_opd_vreg(vreg);
}

/*
 * Emits the number of set bits of operand, a register of type: the sum of the bits is made by adding the halves of ever wider fields, with no multiplication.
 *
 * The result is a register of the same type.
 */
static struct ir_operand
bits_popcount(
	struct fe_irgen *gen,
	enum ir_type type,
	struct ir_operand operand)
{
	struct ir_operand x;
	struct ir_operand t;
	struct ir_operand a;
	struct ir_operand b;
	int64_t m1;
	int64_t m2;
	int64_t m4;

	/* The masks of the fields of 1, 2 and 4 bits. */
	m1 = 0x55555555;
	m2 = 0x33333333;
	m4 = 0x0f0f0f0f;
	if (type == IR_I64) {
		m1 = (int64_t)(((uint64_t)0x55555555UL << 32) | 0x55555555UL);
		m2 = (int64_t)(((uint64_t)0x33333333UL << 32) | 0x33333333UL);
		m4 = (int64_t)(((uint64_t)0x0f0f0f0fUL << 32) | 0x0f0f0f0fUL);
	}

	/* Each field of 2 bits holds the count of its 2 bits. */
	t = bits_binary(gen, IR_LSHR, type, operand, ir_opd_imm(1));
	t = bits_binary(gen, IR_AND, type, t, ir_opd_imm(m1));
	x = bits_binary(gen, IR_SUB, type, operand, t);

	/* Each field of 4 bits holds the count of its 4 bits. */
	a = bits_binary(gen, IR_AND, type, x, ir_opd_imm(m2));
	b = bits_binary(gen, IR_LSHR, type, x, ir_opd_imm(2));
	b = bits_binary(gen, IR_AND, type, b, ir_opd_imm(m2));
	x = bits_binary(gen, IR_ADD, type, a, b);

	/* Each byte holds the count of its bits. */
	t = bits_binary(gen, IR_LSHR, type, x, ir_opd_imm(4));
	x = bits_binary(gen, IR_ADD, type, x, t);
	x = bits_binary(gen, IR_AND, type, x, ir_opd_imm(m4));

	/* The bytes are added into the lowest one. */
	t = bits_binary(gen, IR_LSHR, type, x, ir_opd_imm(8));
	x = bits_binary(gen, IR_ADD, type, x, t);
	t = bits_binary(gen, IR_LSHR, type, x, ir_opd_imm(16));
	x = bits_binary(gen, IR_ADD, type, x, t);
	if (type == IR_I64) {
		t = bits_binary(gen, IR_LSHR, type, x, ir_opd_imm(32));
		x = bits_binary(gen, IR_ADD, type, x, t);
	}

	/* Succeeded: the count is in the low byte. */
	return bits_binary(gen, IR_AND, type, x, ir_opd_imm(0xff));
}

/*
 * Emits the number of trailing zero bits of operand, a register of type, that is not zero: the bits below the lowest set bit are marked and counted.
 *
 * For zero every bit is marked, and the result is the width of the type.
 */
static struct ir_operand
bits_trailing(
	struct fe_irgen *gen,
	enum ir_type type,
	struct ir_operand operand)
{
	struct ir_operand below;
	struct ir_operand inverted;
	ir_vreg vreg;

	/* x - 1 turns the lowest set bit and the zeros below it over; with the inverse of x only the zeros below remain. */
	vreg = ir_emit_unary(&gen->builder, IR_NOT, type, operand);
	inverted = ir_opd_vreg(vreg);
	below = bits_binary(gen, IR_SUB, type, operand, ir_opd_imm(1));
	below = bits_binary(gen, IR_AND, type, inverted, below);

	/* Succeeded: the number of marked bits. */
	return bits_popcount(gen, type, below);
}

/*
 * Emits the number of leading zero bits of a nonzero register x of type.
 */
static struct ir_operand
bits_leading(
	struct fe_irgen *gen,
	enum ir_type type,
	struct ir_operand x)
{
	struct ir_operand result;
	struct ir_operand t;
	unsigned shift;
	ir_vreg vreg;

	/* The bits below the highest set bit are set, and the zeros that remain are the leading ones. */
	result = x;
	for (shift = 1;
	     shift < (type == IR_I64 ? 64U : 32U);
	     shift *= 2) {
		t = bits_binary(gen, IR_LSHR, type, result, ir_opd_imm(shift));
		result = bits_binary(gen, IR_OR, type, result, t);
	}

	vreg = ir_emit_unary(&gen->builder, IR_NOT, type, result);
	result = bits_popcount(gen, type, ir_opd_vreg(vreg));

	/* Succeeded: the leading-zero count. */
	return result;
}

/*
 * Generates __builtin_clrsb{,l,ll}: clz(((x ^ (x >> (W - 1))) << 1) | 1),
 * which evaluates to W - 1 for 0 and -1 without relying on clz(0).
 */
static int
irgen_clrsb(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value argument;
	struct ir_operand x;
	struct ir_operand sign;
	struct ir_operand y;
	struct ir_operand shifted;
	struct ir_operand z;
	struct ir_operand result;
	enum ir_type type;
	unsigned width;
	ir_vreg vreg;
	int status;

	status = fe_irgen_rvalue(gen, call->args[0], &argument);
	if (status != 0)
		return -1;

	atomic_open_block(gen);
	type = fe_type_ir(gen->ctx, call->args[0]->type);
	width = (type == IR_I64) ? 64U : 32U;

	x = argument.operand;
	if (x.kind != IR_OPD_VREG) {
		vreg = ir_emit_copy(&gen->builder, type, x);
		x = ir_opd_vreg(vreg);
	}

	sign = bits_binary(gen, IR_ASHR, type, x, ir_opd_imm(width - 1));
	y = bits_binary(gen, IR_XOR, type, x, sign);
	shifted = bits_binary(gen, IR_SHL, type, y, ir_opd_imm(1));
	z = bits_binary(gen, IR_OR, type, shifted, ir_opd_imm(1));
	result = bits_leading(gen, type, z);
	if (type == IR_I64) {
		vreg = ir_emit_convert(&gen->builder, IR_TRUNC, IR_I32, IR_I64, result);
		result = ir_opd_vreg(vreg);
	}

	atomic_set_scalar(value, IR_I32, result);

	/* Succeeded: the redundant sign-bit count. */
	return 0;
}

/*
 * Generates the count of a bit builtin with integer operations of the IR, which every target has.
 *
 * The leading zeros are the inverse of the value with all bits below its
 * highest set bit smeared on, counted; the trailing zeros are counted by
 * bits_trailing; ffs adds one and gives zero for zero.
 */
static int
irgen_bits(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value argument;
	struct ir_operand x;
	struct ir_operand result;
	struct ir_operand mask;
	enum ir_type type;
	unsigned family;
	ir_vreg vreg;
	int status;

	/* The argument was converted to the type of the form. */
	status = fe_irgen_rvalue(gen, call->args[0], &argument);
	if (status != 0)
		return -1;

	atomic_open_block(gen);

	/* The back ends take a register as the first operand of an operation that is not commutative. */
	type = fe_type_ir(gen->ctx, call->args[0]->type);
	x = argument.operand;
	if (x.kind != IR_OPD_VREG) {
		vreg = ir_emit_copy(&gen->builder, type, x);
		x = ir_opd_vreg(vreg);
	}

	family = ((unsigned)call->builtin - (unsigned)FE_BUILTIN_CLZ) / 3;
	switch (family) {
	case 0:
		result = bits_leading(gen, type, x);
		break;

	case 1:
		result = bits_trailing(gen, type, x);
		break;

	case 2:
		result = bits_popcount(gen, type, x);
		break;

	case 3:
		result = bits_popcount(gen, type, x);
		result = bits_binary(gen, IR_AND, type, result, ir_opd_imm(1));
		break;

	default:
		result = bits_trailing(gen, type, x);
		break;
	}

	/* The count is an int. */
	if (type == IR_I64) {
		vreg = ir_emit_convert(&gen->builder, IR_TRUNC, IR_I32, IR_I64, result);
		result = ir_opd_vreg(vreg);
	}

	/* ffs is the count plus one, and zero for zero. */
	if (family == 4) {
		vreg = ir_emit_compare(&gen->builder, IR_ICMP, IR_NE, type, x, ir_opd_imm(0));
		vreg = ir_emit_unary(&gen->builder, IR_NEG, IR_I32, ir_opd_vreg(vreg));
		mask = ir_opd_vreg(vreg);
		result = bits_binary(gen, IR_ADD, IR_I32, result, ir_opd_imm(1));
		result = bits_binary(gen, IR_AND, IR_I32, result, mask);
	}

	atomic_set_scalar(value, IR_I32, result);

	/* Succeeded: the count. */
	return 0;
}

/*
 * Generates a memcpy or memset of a constant length as a block copy or fill.
 *
 * The alignment is 1, so a target that cannot access unaligned memory copies
 * byte by byte.  The value is the destination.
 */
static int
irgen_library_block(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	uint64_t length,
	struct fe_value *value)
{
	struct fe_value destination;
	struct fe_value other;
	struct ir_operand address;
	enum ir_type pointer_type;
	ir_vreg vreg;
	int status;

	/* The arguments are evaluated from left to right. */
	status = fe_irgen_rvalue(gen, call->args[0], &destination);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[1], &other);
	if (status != 0)
		return -1;

	atomic_open_block(gen);

	/* The destination is a register, which is also the value of the call. */
	pointer_type = ir_pointer_type(gen->module);
	address = destination.operand;
	if (address.kind != IR_OPD_VREG) {
		vreg = ir_emit_copy(&gen->builder, pointer_type, address);
		address = ir_opd_vreg(vreg);
	}

	/* A zero length does nothing. */
	if (length != 0) {
		if (call->builtin == FE_BUILTIN_MEMCPY) {
			/* The source is a register too. */
			if (other.operand.kind != IR_OPD_VREG) {
				vreg = ir_emit_copy(&gen->builder, pointer_type, other.operand);
				other.operand = ir_opd_vreg(vreg);
			}

			ir_emit_memcpy(&gen->builder, address, other.operand, length, 1);
		} else {
			ir_emit_memset(&gen->builder, address, other.operand, length, 1);
		}
	}

	atomic_set_scalar(value, pointer_type, address);

	/* Succeeded: the block is copied or filled. */
	return 0;
}

/*
 * Generates a builtin that stands for a function of <string.h>: a call of the function of the same name.
 *
 * The functions are the ones of the library; the symbol is the undefined
 * external of the module, and is the same one a declaration in <string.h>
 * makes.
 */
static int
irgen_library(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	const struct library_entry *entry;
	struct fe_const length;
	int is_constant;
	int status;

	entry = library_find(call->builtin);
	if (entry == NULL)
		return -1;

	/* An object of the name, declared after the call, cannot be called either. */
	if (library_name_is_object(gen->ctx, entry->name) != 0) {
		zc_error(gen->ctx->diag, &call->loc, "'%s' is not a function", entry->name);
		return -1;
	}

	/* memcpy and memset of a constant length are done in place. */
	if (call->builtin == FE_BUILTIN_MEMCPY || call->builtin == FE_BUILTIN_MEMSET) {
		is_constant = fe_const_probe(gen->ctx, call->args[2]);
		if (is_constant != 0) {
			status = fe_const_eval(gen->ctx, call->args[2], FE_CONST_INTEGRAL, &length);
			if (status == 1 && length.kind == FE_CONST_INT)
				return irgen_library_block(gen, call, length.bits, value);
		}
	}

	/* Everything else is a call; noreturn functions terminate the block. */
	status = library_emit_call(gen, call, entry->name, value);
	if (status == 0 && entry->noreturn != 0)
		ir_emit_unreachable(&gen->builder);

	return status;
}

/*
 * Emits a call of the function of that name with the arguments of the builtin call, in order from the left, and makes its result the value.
 */
static int
library_emit_call(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	const char *function,
	struct fe_value *value)
{
	const struct library_entry *entry;
	struct fe_value argument;
	struct ir_call *ir_call;
	struct ir_operand copy;
	struct ir_operand source;
	enum ir_type pointer_type;
	uint64_t size;
	unsigned align;
	unsigned copy_align;
	uint32_t number;
	uint32_t slot;
	unsigned index;
	ir_vreg vreg;
	ir_vreg result;
	int status;

	/* An object of the name, declared after the call, cannot be called either. */
	if (library_name_is_object(gen->ctx, function) != 0) {
		zc_error(gen->ctx->diag, &call->loc, "'%s' is not a function", function);
		return -1;
	}

	/* The arguments are read from left to right. */
	ir_call = ir_call_new(gen->module, call->arg_count);
	pointer_type = ir_pointer_type(gen->module);
	for (index = 0; index < call->arg_count; index++) {
		status = fe_irgen_rvalue(gen, call->args[index], &argument);
		if (status != 0)
			return -1;

		/* Aggregate arguments (such as va_list on arm64) are copied to a temporary slot. */
		if (argument.kind == FE_VALUE_ADDRESS && argument.type == IR_BLK) {
			size = fe_type_size(gen->ctx, call->args[index]->type, &call->args[index]->loc);
			align = fe_type_align(gen->ctx, call->args[index]->type);
			slot = ir_slot_new(gen->func, size, align, NULL);
			ir_slot_at(gen->func, slot)->scope = gen->builder.scope;
			atomic_open_block(gen);
			copy = ir_opd_vreg(ir_emit_slotaddr(&gen->builder, slot));
			source = argument.operand;
			if (argument.offset != 0) {
				if (source.kind != IR_OPD_VREG) {
					vreg = ir_emit_copy(&gen->builder, pointer_type, source);
					source = ir_opd_vreg(vreg);
				}

				vreg = ir_emit_binary(&gen->builder, IR_ADD, pointer_type, source, ir_opd_imm((uint64_t)argument.offset));
				source = ir_opd_vreg(vreg);
			}

			if (source.kind != IR_OPD_VREG) {
				vreg = ir_emit_copy(&gen->builder, pointer_type, source);
				source = ir_opd_vreg(vreg);
			}

			copy_align = align;
			if (argument.align != 0 && argument.align < copy_align)
				copy_align = argument.align;

			if (copy_align == 0)
				copy_align = 1;

			if (size != 0)
				ir_emit_memcpy(&gen->builder, copy, source, size, copy_align);

			ir_call->args[index].value = copy;
			ir_call->args[index].type = IR_BLK;
			ir_call->args[index].agg = fe_type_agg(gen->ctx, call->args[index]->type);
			ir_call->args[index].ext = IR_EXT_NONE;
		} else {
			ir_call->args[index].value = argument.operand;
			ir_call->args[index].type = fe_type_ir(gen->ctx, call->args[index]->type);
			ir_call->args[index].ext = library_ext(gen->ctx, call->args[index]->type);
		}
	}

	atomic_open_block(gen);

	/* The function is an undefined external symbol of the module. */
	entry = library_find(call->builtin);
	number = ir_symbol_get(gen->module, function, IR_SYM_FUNCTION);
	ir_call->callee = ir_opd_global(number, 0);
	ir_call->arg_count = call->arg_count;
	ir_call->fixed_count = call->arg_count;
	ir_call->variadic = 0;
	if (entry != NULL && entry->variadic != 0) {
		ir_call->variadic = 1;
		ir_call->fixed_count = entry->arg_count;
	}

	ir_call->unprototyped = 0;
	ir_call->ret_type = fe_type_ir(gen->ctx, call->type);
	ir_call->ret_ext = library_ext(gen->ctx, call->type);

	result = ir_emit_call(&gen->builder, ir_call);
	if (ir_call->ret_type == IR_VOID)
		atomic_set_none(value);
	else
		atomic_set_scalar(value, ir_call->ret_type, ir_opd_vreg(result));

	/* Succeeded: the result of the call. */
	return 0;
}

/*
 * Finds the entry of the libm table that the name of a builtin stands for, and the form of the name in *form, or NULL.
 *
 * The name is __builtin_ and the name of a function, which is the double
 * form, or that with f (the float form) or l (the long double form) after it.
 * A name that is exactly a base is the double form before any suffix is cut,
 * so a base that ends in f or l (ceil, modf, erf) is not misread.
 */
static const struct libm_entry *
libm_find(
	const char *name,
	enum fe_type_kind *form)
{
	const struct libm_entry *found;
	const char *rest;
	size_t count;
	size_t index;
	size_t length;
	size_t base_length;

	/* The name begins with __builtin_. */
	if (strncmp(name, "__builtin_", 10) != 0)
		return NULL;

	rest = name + 10;
	length = strlen(rest);
	count = sizeof(libm_table) / sizeof(libm_table[0]);

	/* The whole name is a base: the double form. */
	found = NULL;
	for (index = 0; index < count; index++) {
		if (strcmp(rest, libm_table[index].base) == 0) {
			*form = FE_TY_DOUBLE;
			found = &libm_table[index];
			return found;
		}
	}

	/* One more letter, f or l, after a base: the float or the long double form. */
	if (length < 2)
		return NULL;

	if (rest[length - 1] != 'f' && rest[length - 1] != 'l')
		return NULL;

	for (index = 0; index < count; index++) {
		base_length = strlen(libm_table[index].base);
		if (base_length + 1 != length)
			continue;

		if (strncmp(rest, libm_table[index].base, base_length) != 0)
			continue;

		*form = FE_TY_FLOAT;
		if (rest[length - 1] == 'l')
			*form = FE_TY_LDOUBLE;

		found = &libm_table[index];
		return found;
	}

	/* The name is not that of a function of <math.h>. */
	return NULL;
}

/*
 * Makes the type of a kind of the libm table in the form of the name.
 */
static const struct fe_type *
libm_type(
	struct fe_ctx *ctx,
	enum libm_kind kind,
	enum fe_type_kind form)
{
	const struct fe_type *type;

	/* The integers. */
	if (kind == LIBM_INT)
		return ctx->basic[FE_TY_INT];

	if (kind == LIBM_LONG)
		return ctx->basic[FE_TY_LONG];

	if (kind == LIBM_LONG_LONG)
		return ctx->basic[FE_TY_LLONG];

	if (kind == LIBM_INT_POINTER) {
		type = fe_type_pointer(ctx, ctx->basic[FE_TY_INT]);
		return type;
	}

	/* The real type of the form, or a pointer to it. */
	type = ctx->basic[form];
	if (kind == LIBM_REAL_POINTER)
		type = fe_type_pointer(ctx, type);

	return type;
}

/*
 * Types a builtin that stands for a function of <math.h>.
 *
 * Each argument is converted as the prototype of the function of that form
 * says, so the call needs no declaration and has the type of the function's
 * result.
 */
static struct fe_expr *
builtin_libm(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	const struct libm_entry *entry;
	struct fe_expr *converted;
	struct fe_expr *node;
	enum fe_type_kind form;
	unsigned index;
	int failed;

	entry = libm_find(call->name, &form);
	if (entry == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The name of the function is the symbol of the call, so an object of that name in the unit cannot be called. */
	if (library_name_is_object(ctx, call->name + 10) != 0) {
		zc_error(ctx->diag, &call->loc, "'%s' is not a function", call->name + 10);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Converts the arguments in order, whether or not an earlier one failed. */
	failed = 0;
	for (index = 0; index < call->arg_count && index < LIBM_MAX_ARGUMENTS; index++) {
		converted = fe_sema_assign_convert(ctx, call->args[index], libm_type(ctx, entry->arguments[index], form), "argument");
		if (is_failed_operand(ctx, converted) != 0)
			failed = 1;

		call->args[index] = converted;
	}

	if (failed != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The call has the type of the result of the function. */
	call->type = libm_type(ctx, entry->result, form);
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Generates a builtin that stands for a function of <math.h>: a call of the function of the name without the __builtin_.
 */
static int
irgen_libm(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	int status;

	/* The name of the function follows the 10 characters of __builtin_. */
	status = library_emit_call(gen, call, call->name + 10, value);
	return status;
}

/*
 * Tells whether type is float, double or long double, whatever its qualifiers: 1 or 0.
 */
static int
is_real_floating(
	const struct fe_type *type)
{
	/* The kind does not change with the qualifiers. */
	if (type->kind == FE_TY_FLOAT || type->kind == FE_TY_DOUBLE || type->kind == FE_TY_LDOUBLE)
		return 1;

	return 0;
}

/*
 * Converts the argument number index of a builtin call to the real type, or reports that it is not a real number: the converted argument, or NULL.
 */
static struct fe_expr *
convert_real_argument(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	unsigned index,
	const struct fe_type *type)
{
	struct fe_expr *argument;
	struct fe_expr *converted;
	int is_arithmetic;

	/* A complex number, a pointer and an aggregate are the wrong kind. */
	argument = call->args[index];
	is_arithmetic = fe_type_is_arithmetic(argument->type);
	if (is_arithmetic == 0) {
		zc_error(ctx->diag, &argument->loc, "the argument of '%s' is not a real number", call->name);
		return NULL;
	}

	/* Succeeded: the argument has the wanted type. */
	converted = fe_sema_convert(ctx, argument, type);
	return converted;
}

/*
 * Types the classification builtins of <math.h>, __builtin_fabs and __builtin_copysign.
 *
 * isnan and its relatives take the argument as it is, so that a float is not
 * widened before it is looked at; the comparison macros convert both
 * arguments to their common type; the f and l forms and fabs and copysign
 * convert to their type.  The classifications and the comparisons give an
 * int, fabs and copysign the real type of the form.
 */
static struct fe_expr *
builtin_classify(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	const struct fe_type *type;
	const struct fe_type *common;
	const struct fe_type *left;
	const struct fe_type *right;
	struct fe_expr *converted;
	struct fe_expr *node;
	unsigned index;
	unsigned count;
	int is_result_real;
	int failed;

	type = NULL;
	count = 0;
	is_result_real = 0;

	/* The builtins that convert their arguments to one type say which. */
	switch (call->builtin) {
	case FE_BUILTIN_SIGNBITF:
		type = ctx->basic[FE_TY_FLOAT];
		count = 1;
		break;

	case FE_BUILTIN_SIGNBITL:
		type = ctx->basic[FE_TY_LDOUBLE];
		count = 1;
		break;

	case FE_BUILTIN_FABS:
		type = ctx->basic[FE_TY_DOUBLE];
		count = 1;
		is_result_real = 1;
		break;

	case FE_BUILTIN_FABSF:
		type = ctx->basic[FE_TY_FLOAT];
		count = 1;
		is_result_real = 1;
		break;

	case FE_BUILTIN_FABSL:
		type = ctx->basic[FE_TY_LDOUBLE];
		count = 1;
		is_result_real = 1;
		break;

	case FE_BUILTIN_COPYSIGN:
		type = ctx->basic[FE_TY_DOUBLE];
		count = 2;
		is_result_real = 1;
		break;

	case FE_BUILTIN_COPYSIGNF:
		type = ctx->basic[FE_TY_FLOAT];
		count = 2;
		is_result_real = 1;
		break;

	case FE_BUILTIN_COPYSIGNL:
		type = ctx->basic[FE_TY_LDOUBLE];
		count = 2;
		is_result_real = 1;
		break;

	default:
		break;
	}

	call->type = ctx->basic[FE_TY_INT];
	call->is_lvalue = 0;

	if (type != NULL) {
		failed = 0;
		for (index = 0; index < count; index++) {
			converted = convert_real_argument(ctx, call, index, type);
			if (converted == NULL)
				failed = 1;
			else
				call->args[index] = converted;
		}

		if (failed != 0) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		if (is_result_real != 0)
			call->type = type;

		/* Succeeded: the typed call. */
		return call;
	}

	/* fpclassify takes five ints and then the number. */
	if (call->builtin == FE_BUILTIN_FPCLASSIFY) {
		failed = 0;
		for (index = 0; index < 5; index++) {
			converted = convert_integer_argument(ctx, call, index, ctx->basic[FE_TY_INT]);
			if (converted == NULL)
				failed = 1;
			else
				call->args[index] = converted;
		}

		if (is_real_floating(call->args[5]->type) == 0) {
			zc_error(ctx->diag, &call->args[5]->loc, "the argument of '%s' is not a real floating type", call->name);
			failed = 1;
		}

		if (failed != 0) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		/* Succeeded: the typed call. */
		return call;
	}

	/* The comparison macros take two real numbers of which one is floating, and compare them in their common type. */
	if (call->arg_count == 2) {
		left = call->args[0]->type;
		right = call->args[1]->type;
		if (fe_type_is_arithmetic(left) == 0 || fe_type_is_arithmetic(right) == 0 ||
		    (is_real_floating(left) == 0 && is_real_floating(right) == 0)) {
			zc_error(ctx->diag, &call->loc, "the arguments of '%s' are not real numbers of which one is floating", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		common = fe_type_usual_arith(ctx, left, right);
		call->args[0] = fe_sema_convert(ctx, call->args[0], common);
		call->args[1] = fe_sema_convert(ctx, call->args[1], common);

		/* Succeeded: the typed call. */
		return call;
	}

	/* The others look at a number of a real floating type, which is not converted. */
	if (is_real_floating(call->args[0]->type) == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "the argument of '%s' is not a real floating type", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __builtin_choose_expr(c, a, b): the node of a when the integer constant c is not zero, and the node of b when it is.
 *
 * The argument that is not chosen is never typed, so it may name a type or a
 * member that the chosen one makes unnecessary.
 */
static struct fe_expr *
builtin_choose_expr(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *condition;
	struct fe_expr *chosen;
	struct fe_expr *node;
	struct fe_const value;
	int status;

	/* The three arguments are all needed. */
	if (call->arg_count != 3) {
		zc_error(ctx->diag, &call->loc, "'%s' takes 3 argument(s), not %u", call->name, call->arg_count);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The condition is typed first and has to be an integer constant. */
	condition = fe_sema_expr(ctx, call->args[0]);
	if (is_failed_operand(ctx, condition) == 0)
		condition = fe_sema_rvalue(ctx, condition);

	if (is_failed_operand(ctx, condition) != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	status = fe_const_eval(ctx, condition, FE_CONST_INTEGRAL, &value);
	if (status != 1 || value.kind != FE_CONST_INT) {
		zc_error(ctx->diag, &condition->loc, "the first argument of '%s' is not an integer constant", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The chosen argument is the node; an lvalue stays an lvalue. */
	chosen = call->args[2];
	if (value.bits != 0 || value.bits_high != 0)
		chosen = call->args[1];

	node = fe_sema_expr(ctx, chosen);

	/* Succeeded: the typed argument. */
	return node;
}

/*
 * Tells which value classify_bound makes.
 */
enum classify_bound_kind {
	CLASSIFY_ZERO,
	CLASSIFY_INFINITY,
	CLASSIFY_MINIMUM
};

/*
 * Returns the floating format of a real floating type.
 */
static enum zc_fp_format
classify_format(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	/* float and double have one format on every target; long double is the target's. */
	if (type->kind == FE_TY_FLOAT)
		return ZC_FP_BINARY32;

	if (type->kind == FE_TY_DOUBLE)
		return ZC_FP_BINARY64;

	return ctx->target->long_double_format;
}

/*
 * Returns the offset of the byte that holds the sign bit in an object of the type.
 *
 * The sign is the top bit of the object: the last byte of the format where
 * the low byte is first, and the first byte otherwise.
 */
static unsigned
classify_sign_offset(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	enum zc_fp_format format;
	unsigned size;

	if (ctx->target->big_endian != 0)
		return 0;

	format = classify_format(ctx, type);
	size = zc_fp_format_size(format);
	return size - 1;
}

/*
 * Makes the constant zero, infinity or smallest normal number of a type, with the sign, and returns its register.
 */
static struct ir_operand
classify_bound(
	struct fe_irgen *gen,
	const struct fe_type *type,
	enum classify_bound_kind which,
	int negative)
{
	struct ir_operand operand;
	struct zc_fp value;
	enum zc_fp_format format;
	const char *text;

	memset(&value, 0, sizeof(value));
	if (which == CLASSIFY_ZERO) {
		value.kind = ZC_FP_ZERO;
	} else if (which == CLASSIFY_INFINITY) {
		value.kind = ZC_FP_INFINITE;
	} else {
		/* The smallest normal number is two to the least exponent of the format. */
		format = classify_format(gen->ctx, type);
		text = "1p-126";
		if (format == ZC_FP_BINARY64)
			text = "1p-1022";
		else if (format != ZC_FP_BINARY32)
			text = "1p-16382";

		zc_fp_parse_hex(text, strlen(text), format, &value);
	}

	value.negative = negative;
	operand = fe_irgen_float_constant(gen, type, &value);
	return operand;
}

/*
 * Returns the operand as a register of the type.
 */
static struct ir_operand
classify_register(
	struct fe_irgen *gen,
	enum ir_type type,
	struct ir_operand operand)
{
	ir_vreg vreg;

	/* A register is itself. */
	if (operand.kind == IR_OPD_VREG)
		return operand;

	vreg = ir_emit_copy(&gen->builder, type, operand);
	return ir_opd_vreg(vreg);
}

/*
 * Emits the comparison of two numbers of a type and returns the 0 or 1 it gives, an I32.
 */
static struct ir_operand
classify_compare(
	struct fe_irgen *gen,
	enum ir_cond cond,
	enum ir_type type,
	struct ir_operand left,
	struct ir_operand right)
{
	ir_vreg vreg;

	vreg = ir_emit_compare(&gen->builder, IR_FCMP, cond, type, left, right);
	return ir_opd_vreg(vreg);
}

/*
 * Stores the number into a temporary of its type and returns the address of the temporary; *align is the alignment of the type.
 */
static struct ir_operand
classify_spill(
	struct fe_irgen *gen,
	const struct zc_loc *loc,
	const struct fe_type *type,
	struct ir_operand number,
	unsigned *align)
{
	uint64_t size;
	uint32_t slot;
	ir_vreg address;

	size = fe_type_size(gen->ctx, type, loc);
	*align = fe_type_align(gen->ctx, type);
	slot = ir_slot_new(gen->func, size, *align, NULL);
	ir_slot_at(gen->func, slot)->scope = gen->builder.scope;
	address = ir_emit_slotaddr(&gen->builder, slot);
	ir_emit_store(&gen->builder, fe_type_ir(gen->ctx, type), ir_opd_vreg(address), 0, number, *align, 0);
	return ir_opd_vreg(address);
}

/*
 * Reads the byte that holds the sign bit of the number at address and returns it widened to an I32.
 */
static struct ir_operand
classify_sign_byte(
	struct fe_irgen *gen,
	const struct fe_type *type,
	struct ir_operand address)
{
	ir_vreg vreg;
	unsigned offset;

	offset = classify_sign_offset(gen->ctx, type);
	vreg = ir_emit_load(&gen->builder, IR_I8, address, (int64_t)offset, 1, 0);
	vreg = ir_emit_convert(&gen->builder, IR_ZEXT, IR_I32, IR_I8, ir_opd_vreg(vreg));
	return ir_opd_vreg(vreg);
}

/*
 * Writes the low byte of an I32 over the byte that holds the sign bit of the number at address.
 */
static void
classify_store_sign_byte(
	struct fe_irgen *gen,
	const struct fe_type *type,
	struct ir_operand address,
	struct ir_operand byte)
{
	ir_vreg vreg;
	unsigned offset;

	offset = classify_sign_offset(gen->ctx, type);
	vreg = ir_emit_convert(&gen->builder, IR_TRUNC, IR_I8, IR_I32, byte);
	ir_emit_store(&gen->builder, IR_I8, address, (int64_t)offset, ir_opd_vreg(vreg), 1, 0);
}

/*
 * Returns the sign bit of a number of a type as 0 or 1, an I32.
 */
static struct ir_operand
classify_sign(
	struct fe_irgen *gen,
	const struct zc_loc *loc,
	const struct fe_type *type,
	struct ir_operand number)
{
	struct ir_operand address;
	struct ir_operand byte;
	unsigned align;

	address = classify_spill(gen, loc, type, number, &align);
	byte = classify_sign_byte(gen, type, address);
	return bits_binary(gen, IR_LSHR, IR_I32, byte, ir_opd_imm(7));
}

/*
 * Returns 1 when x is an infinity, as an I32.
 */
static struct ir_operand
classify_is_infinity(
	struct fe_irgen *gen,
	const struct fe_type *type,
	struct ir_operand x)
{
	struct ir_operand positive;
	struct ir_operand negative;
	enum ir_type ir_type;

	ir_type = fe_type_ir(gen->ctx, type);
	positive = classify_compare(gen, IR_FEQ, ir_type, x, classify_bound(gen, type, CLASSIFY_INFINITY, 0));
	negative = classify_compare(gen, IR_FEQ, ir_type, x, classify_bound(gen, type, CLASSIFY_INFINITY, 1));
	return bits_binary(gen, IR_OR, IR_I32, positive, negative);
}

/*
 * Returns 1 when x is neither an infinity nor a NaN, as an I32.
 */
static struct ir_operand
classify_is_finite(
	struct fe_irgen *gen,
	const struct fe_type *type,
	struct ir_operand x)
{
	struct ir_operand below;
	struct ir_operand above;
	enum ir_type ir_type;

	ir_type = fe_type_ir(gen->ctx, type);
	below = classify_compare(gen, IR_FLT, ir_type, x, classify_bound(gen, type, CLASSIFY_INFINITY, 0));
	above = classify_compare(gen, IR_FGT, ir_type, x, classify_bound(gen, type, CLASSIFY_INFINITY, 1));
	return bits_binary(gen, IR_AND, IR_I32, below, above);
}

/*
 * Returns 1 when x is a finite number of at least the smallest normal magnitude, as an I32.
 */
static struct ir_operand
classify_is_normal(
	struct fe_irgen *gen,
	const struct fe_type *type,
	struct ir_operand x)
{
	struct ir_operand a;
	struct ir_operand b;
	struct ir_operand c;
	struct ir_operand d;
	enum ir_type ir_type;

	/* A positive number from the minimum up to below infinity, or a negative number from the minimum down to above minus infinity. */
	ir_type = fe_type_ir(gen->ctx, type);
	a = classify_compare(gen, IR_FGE, ir_type, x, classify_bound(gen, type, CLASSIFY_MINIMUM, 0));
	b = classify_compare(gen, IR_FLT, ir_type, x, classify_bound(gen, type, CLASSIFY_INFINITY, 0));
	c = classify_compare(gen, IR_FLE, ir_type, x, classify_bound(gen, type, CLASSIFY_MINIMUM, 1));
	d = classify_compare(gen, IR_FGT, ir_type, x, classify_bound(gen, type, CLASSIFY_INFINITY, 1));
	a = bits_binary(gen, IR_AND, IR_I32, a, b);
	c = bits_binary(gen, IR_AND, IR_I32, c, d);
	return bits_binary(gen, IR_OR, IR_I32, a, c);
}

/*
 * Returns the value that is v where the condition (0 or 1) holds and r where it does not, an I32: r xor ((r xor v) and -c).
 */
static struct ir_operand
classify_select(
	struct fe_irgen *gen,
	struct ir_operand r,
	struct ir_operand condition,
	struct ir_operand v)
{
	struct ir_operand t;
	ir_vreg mask;

	t = bits_binary(gen, IR_XOR, IR_I32, r, v);
	mask = ir_emit_unary(&gen->builder, IR_NEG, IR_I32, condition);
	t = bits_binary(gen, IR_AND, IR_I32, t, ir_opd_vreg(mask));
	return bits_binary(gen, IR_XOR, IR_I32, r, t);
}

/*
 * Generates fabs and copysign: the sign byte of the first number is cleared, and for copysign filled with the sign of the second.
 */
static struct ir_operand
classify_sign_operation(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct ir_operand x,
	struct ir_operand y,
	int is_copy)
{
	struct ir_operand address;
	struct ir_operand other;
	struct ir_operand byte;
	struct ir_operand sign;
	const struct fe_type *type;
	enum ir_type ir_type;
	unsigned align;
	unsigned other_align;
	ir_vreg vreg;

	type = call->type;
	ir_type = fe_type_ir(gen->ctx, type);
	address = classify_spill(gen, &call->loc, type, x, &align);
	byte = classify_sign_byte(gen, type, address);
	byte = bits_binary(gen, IR_AND, IR_I32, byte, ir_opd_imm(0x7f));

	/* copysign takes the sign bit of the other number. */
	if (is_copy != 0) {
		other = classify_spill(gen, &call->loc, type, y, &other_align);
		sign = classify_sign_byte(gen, type, other);
		sign = bits_binary(gen, IR_AND, IR_I32, sign, ir_opd_imm(0x80));
		byte = bits_binary(gen, IR_OR, IR_I32, byte, sign);
	}

	classify_store_sign_byte(gen, type, address, byte);
	vreg = ir_emit_load(&gen->builder, ir_type, address, 0, align, 0);
	return ir_opd_vreg(vreg);
}

/*
 * Generates the classification builtins of <math.h>, fabs and copysign with operations of the IR, so no function is called.
 *
 * The arguments are read from left to right.  A number is compared with
 * constants made in its own type; its sign is read from the byte that holds
 * it, since a comparison cannot tell -0 from 0.
 */
static int
irgen_classify(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value arguments[6];
	struct ir_operand x;
	struct ir_operand y;
	struct ir_operand result;
	struct ir_operand t;
	struct ir_operand s;
	const struct fe_type *type;
	enum ir_type ir_type;
	unsigned number;
	unsigned index;
	ir_vreg vreg;
	int status;

	/* The arguments are read from left to right. */
	for (index = 0; index < call->arg_count; index++) {
		status = fe_irgen_rvalue(gen, call->args[index], &arguments[index]);
		if (status != 0)
			return -1;
	}

	atomic_open_block(gen);

	/* The number is the last argument of fpclassify, and the first of the others. */
	number = 0;
	if (call->builtin == FE_BUILTIN_FPCLASSIFY)
		number = 5;

	type = call->args[number]->type;
	ir_type = fe_type_ir(gen->ctx, type);
	x = classify_register(gen, ir_type, arguments[number].operand);
	y = x;
	if (call->arg_count == 2)
		y = classify_register(gen, ir_type, arguments[1].operand);

	switch (call->builtin) {
	case FE_BUILTIN_ISNAN:
		result = classify_compare(gen, IR_FNE, ir_type, x, x);
		break;

	case FE_BUILTIN_ISINF:
		result = classify_is_infinity(gen, type, x);
		break;

	case FE_BUILTIN_ISFINITE:
		result = classify_is_finite(gen, type, x);
		break;

	case FE_BUILTIN_ISNORMAL:
		result = classify_is_normal(gen, type, x);
		break;

	case FE_BUILTIN_SIGNBIT:
	case FE_BUILTIN_SIGNBITF:
	case FE_BUILTIN_SIGNBITL:
		result = classify_sign(gen, &call->loc, type, x);
		break;

	case FE_BUILTIN_ISINF_SIGN:
		/* The sign gives 1 or -1, and the result is that for an infinity and 0 otherwise. */
		s = classify_sign(gen, &call->loc, type, x);
		vreg = ir_emit_unary(&gen->builder, IR_NEG, IR_I32, s);
		t = bits_binary(gen, IR_OR, IR_I32, ir_opd_vreg(vreg), ir_opd_imm(1));
		s = classify_is_infinity(gen, type, x);
		vreg = ir_emit_unary(&gen->builder, IR_NEG, IR_I32, s);
		result = bits_binary(gen, IR_AND, IR_I32, t, ir_opd_vreg(vreg));
		break;

	case FE_BUILTIN_FPCLASSIFY:
		/* The subnormal value is the answer unless one of the other cases holds, and the cases exclude each other. */
		result = classify_register(gen, IR_I32, arguments[3].operand);
		s = classify_compare(gen, IR_FEQ, ir_type, x, classify_bound(gen, type, CLASSIFY_ZERO, 0));
		result = classify_select(gen, result, s, arguments[4].operand);
		s = classify_is_normal(gen, type, x);
		result = classify_select(gen, result, s, arguments[2].operand);
		s = classify_is_infinity(gen, type, x);
		result = classify_select(gen, result, s, arguments[1].operand);
		s = classify_compare(gen, IR_FNE, ir_type, x, x);
		result = classify_select(gen, result, s, arguments[0].operand);
		break;

	case FE_BUILTIN_ISGREATER:
		result = classify_compare(gen, IR_FGT, ir_type, x, y);
		break;

	case FE_BUILTIN_ISGREATEREQUAL:
		result = classify_compare(gen, IR_FGE, ir_type, x, y);
		break;

	case FE_BUILTIN_ISLESS:
		result = classify_compare(gen, IR_FLT, ir_type, x, y);
		break;

	case FE_BUILTIN_ISLESSEQUAL:
		result = classify_compare(gen, IR_FLE, ir_type, x, y);
		break;

	case FE_BUILTIN_ISLESSGREATER:
		t = classify_compare(gen, IR_FLT, ir_type, x, y);
		s = classify_compare(gen, IR_FGT, ir_type, x, y);
		result = bits_binary(gen, IR_OR, IR_I32, t, s);
		break;

	case FE_BUILTIN_ISUNORDERED:
		t = classify_compare(gen, IR_FNE, ir_type, x, x);
		s = classify_compare(gen, IR_FNE, ir_type, y, y);
		result = bits_binary(gen, IR_OR, IR_I32, t, s);
		break;

	case FE_BUILTIN_FABS:
	case FE_BUILTIN_FABSF:
	case FE_BUILTIN_FABSL:
		result = classify_sign_operation(gen, call, x, x, 0);
		break;

	case FE_BUILTIN_COPYSIGN:
	case FE_BUILTIN_COPYSIGNF:
	case FE_BUILTIN_COPYSIGNL:
		result = classify_sign_operation(gen, call, x, y, 1);
		break;

	default:
		zc_internal_error(__FILE__, __LINE__, "a classification builtin the code generator does not know");
		return -1;
	}

	atomic_set_scalar(value, fe_type_ir(gen->ctx, call->type), result);

	/* Succeeded: the value of the builtin. */
	return 0;
}

/*
 * Returns the type, without qualifiers, of the object the pointer argument number index points to: the type, or NULL after a diagnostic.
 *
 * Values referenced: [C17] 7.17.7 (the object of an atomic operation has a
 * complete object type; a function, an array and void are not objects an
 * operation can read or write as one value).
 */
static const struct fe_type *
atomic_pointee(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	unsigned index)
{
	const struct fe_expr *argument;
	const struct fe_type *base;
	int is_complete;

	argument = call->args[index];

	/* The argument has to be a pointer. */
	if (argument->type->kind != FE_TY_POINTER) {
		zc_error(ctx->diag, &argument->loc, "argument %u of '%s' is not a pointer to an object", index + 1, call->name);
		return NULL;
	}

	/* What it points to is a complete object that is not void, a function or an array. */
	base = argument->type->base;
	if (base->kind == FE_TY_VOID || base->kind == FE_TY_FUNCTION || base->kind == FE_TY_ARRAY) {
		zc_error(ctx->diag, &argument->loc, "argument %u of '%s' does not point to an object that can be atomic", index + 1, call->name);
		return NULL;
	}

	is_complete = fe_type_is_complete(base);
	if (is_complete == 0) {
		zc_error(ctx->diag, &argument->loc, "argument %u of '%s' points to an incomplete type", index + 1, call->name);
		return NULL;
	}

	/* Succeeded: the type the object has once its qualifiers are dropped. */
	return base->unqualified;
}

/*
 * Converts the value argument number index of an atomic operation to the type of the object: the converted argument, or NULL after a diagnostic.
 *
 * The value is taken as the right operand of an assignment is: an arithmetic
 * object takes an arithmetic value, a pointer takes a pointer or a null
 * pointer constant, a structure or union takes a compatible one.  A GNU name
 * also converts, with a warning, a pointer of another type and a mix of an
 * integer and a pointer, as GCC and clang let programs do.
 *
 * Procedure referenced: [C17] 6.5.16.1 (simple assignment constraints) and
 * 7.17.7.1 paragraph 2 (the value stored is the converted argument).
 */
static struct fe_expr *
atomic_value_argument(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	unsigned index,
	const struct fe_type *base)
{
	struct fe_expr *argument;
	struct fe_expr *converted;
	struct fe_const constant;
	const struct fe_type *type;
	int is_valid;
	int is_integer;
	int is_gnu;
	int status;

	argument = call->args[index];
	type = argument->type;
	is_valid = 0;
	is_gnu = atomic_is_gnu_name(call->name);

	/* Each kind of object accepts its own kind of value. */
	if (base->kind == FE_TY_STRUCT || base->kind == FE_TY_UNION) {
		is_valid = fe_type_compatible_unqualified(type, base);
	} else if (base->kind == FE_TY_POINTER) {
		/* A pointer to a compatible type or to void, or the null pointer constant. */
		if (type->kind == FE_TY_POINTER) {
			if (type->base->kind == FE_TY_VOID || base->base->kind == FE_TY_VOID)
				is_valid = 1;
			else
				is_valid = fe_type_compatible_unqualified(type->base, base->base);

			/* A GNU name converts a pointer of another type. */
			if (is_valid == 0 && is_gnu != 0) {
				zc_warning(ctx->diag, &argument->loc, "argument %u of '%s' has a pointer type incompatible with the object", index + 1, call->name);
				is_valid = 1;
			}
		} else {
			is_integer = fe_type_is_integer(type);
			if (is_integer != 0) {
				status = fe_const_eval(ctx, argument, FE_CONST_INTEGRAL, &constant);
				if (status == 1 && constant.kind == FE_CONST_INT && constant.bits == 0 && constant.bits_high == 0)
					is_valid = 1;
			}

			/* A GNU name converts another integer to the pointer. */
			if (is_valid == 0 && is_integer != 0 && is_gnu != 0) {
				zc_warning(ctx->diag, &argument->loc, "argument %u of '%s' mixes an integer and a pointer", index + 1, call->name);
				is_valid = 1;
			}
		}
	} else if (base->kind == FE_TY_BOOL) {
		is_valid = fe_type_is_scalar(type);
	} else {
		is_valid = fe_type_is_arithmetic(type);

		/* A GNU name converts a pointer to an integer. */
		is_integer = fe_type_is_integer(base);
		if (type->kind == FE_TY_POINTER && is_integer != 0 && is_gnu != 0) {
			zc_warning(ctx->diag, &argument->loc, "argument %u of '%s' mixes an integer and a pointer", index + 1, call->name);
			is_valid = 1;
		}
	}

	if (is_valid == 0) {
		zc_error(ctx->diag, &argument->loc, "argument %u of '%s' cannot be stored in the object", index + 1, call->name);
		return NULL;
	}

	/* A structure or union is used as it is; everything else is converted to the object's type. */
	if (base->kind == FE_TY_STRUCT || base->kind == FE_TY_UNION)
		return argument;

	converted = fe_sema_convert(ctx, argument, base);

	/* Succeeded: the value of the object's type. */
	return converted;
}

/*
 * Converts count memory order arguments from number first on to int: 0, or -1 after a diagnostic.
 *
 * Values referenced: [C17] 7.17.3 (memory_order is an enumeration; its
 * constants are the integers 0 to 5).
 */
static int
atomic_order_arguments(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	unsigned first,
	unsigned count)
{
	struct fe_expr *converted;
	unsigned index;
	int failed;

	failed = 0;

	/* Each order is an integer, whether or not an earlier one was wrong. */
	for (index = first;
	     index < first + count;
	     index++) {
		converted = convert_integer_argument(ctx, call, index, ctx->basic[FE_TY_INT]);
		if (converted == NULL)
			failed = 1;
		else
			call->args[index] = converted;
	}

	/* Reports whether an order was wrong. */
	if (failed != 0)
		return -1;

	/* Succeeded: every order is an int. */
	return 0;
}

/*
 * Types a lock-free query and folds it to an int constant: 1 when an object of that many bytes is accessed by one instruction.
 *
 * The GNU spellings also take a pointer to the object.  Only its type is
 * looked at, for the alignment of the object, by the function that chooses
 * how the operations on it are done; a null pointer asks about an object that
 * is aligned to its size.
 *
 * Values referenced: [C17] 7.17.5.2 (atomic_is_lock_free); an object of 1, 2,
 * 4 or 8 bytes is accessed by one instruction when it is no wider than
 * zc_target_atomic_inline_max gives for the target and its CPU features, and
 * every other size goes through the library.  The GCC user documentation of
 * __atomic_always_lock_free (the pointer may be used to determine the
 * alignment, and 0 stands for the typical one).
 */
static struct fe_expr *
builtin_atomic_fold_lock_free(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	struct fe_const constant;
	const struct fe_type *object;
	unsigned inline_max;
	int is_integer;
	int is_inline;
	int status;

	/* The size is an integer. */
	is_integer = fe_type_is_integer(call->args[0]->type);
	if (is_integer == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "the argument of '%s' is not an integer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The answer is a constant, so the size has to be one. */
	status = fe_const_eval(ctx, call->args[0], FE_CONST_INTEGRAL, &constant);
	if (status < 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	if (status == 0 || constant.kind != FE_CONST_INT) {
		zc_error(ctx->diag, &call->args[0]->loc, "the argument of '%s' is not an integer constant expression", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The object, when the call names one, has to have the alignment too. */
	object = NULL;
	if (call->arg_count == 2) {
		status = atomic_query_object(ctx, call, &object);
		if (status != 0) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		call->arg_count = 1;
	}

	is_inline = 1;
	if (object != NULL)
		is_inline = fe_type_atomic_is_inline(ctx, object, constant.bits);

	/* The call becomes the constant. */
	call->kind = FE_E_INT;
	call->type = ctx->basic[FE_TY_INT];
	call->int_type = FE_ICT_INT;
	call->int_value = 0;
	if (constant.bits_high == 0 && (constant.bits == 1 || constant.bits == 2 || constant.bits == 4 || constant.bits == 8)) {
		inline_max = zc_target_atomic_inline_max(ctx->target, ctx->module->features);
		if (constant.bits <= inline_max && is_inline != 0)
			call->int_value = 1;
	}

	call->is_lvalue = 0;

	/* Succeeded: the constant. */
	return call;
}

/*
 * Reads what the pointer of a GNU lock-free query points to: 0 with the type in object, NULL for a null pointer; or -1 after a diagnostic.
 *
 * The argument is a const volatile void * to its caller, so it is converted
 * as an assignment converts it for the diagnostics of that.  The type is the
 * one it has before.
 */
static int
atomic_query_object(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	const struct fe_type **object)
{
	struct fe_expr *argument;
	struct fe_expr *converted;
	const struct fe_type *parameter;
	struct fe_const constant;
	unsigned long errors;
	int status;

	/* An argument no pointer parameter takes is diagnosed. */
	*object = NULL;
	argument = call->args[1];
	parameter = fe_type_pointer(ctx, fe_type_qualified(ctx, ctx->basic[FE_TY_VOID], FE_QUAL_CONST | FE_QUAL_VOLATILE));
	errors = ctx->diag->error_count;
	converted = fe_sema_assign_convert(ctx, argument, parameter, "argument");
	if (converted == NULL || ctx->diag->error_count != errors)
		return -1;

	/* A null pointer of any type names no object. */
	status = fe_const_eval(ctx, converted, FE_CONST_INITIALIZER, &constant);
	if (status < 0)
		return -1;

	if (status == 1 && constant.kind == FE_CONST_INT && constant.bits == 0)
		return 0;

	if (status == 1 && constant.kind == FE_CONST_ADDRESS &&
	    constant.symbol == NULL && constant.string == NULL && constant.offset == 0)
		return 0;

	/* An integer that was made a pointer tells nothing of the object. */
	*object = ctx->basic[FE_TY_VOID];
	if (argument->type->kind == FE_TY_POINTER)
		*object = argument->type->base;

	/* Succeeded: the type of the object. */
	return 0;
}

/*
 * Tells whether the type is a bit-precise integer with fewer bits than its size bytes hold: 1 or 0.
 *
 * An instruction works on whole bytes, so its result is not that of such a type.
 */
static int
atomic_bitint_is_narrow(
	const struct fe_type *type,
	uint64_t size)
{
	int is_bitint;

	/* Any other integer fills its bytes. */
	is_bitint = fe_type_is_bitint(type);
	if (is_bitint == 0)
		return 0;

	if (type->bit_width >= size * 8)
		return 0;

	/* Some bits of the object are outside the type. */
	return 1;
}

/*
 * Types __zcc_atomic_fetch_add and the other fetch operations: the type of the object is an integer or a pointer.
 *
 * Under the __zcc_atomic_ names only add and subtract take a pointer, which
 * moves by whole elements: the value is converted to ptrdiff_t and the code
 * multiplies it by the size of what is pointed to.  The GNU spellings,
 * __atomic_ and __sync_, take a pointer for every operation and move it by
 * bytes, with a value that is an integer or a pointer.  They work on the
 * integers of one instruction, and not on a bit-precise one that does not
 * fill its bytes (GCC 14 takes one of 8 bits, clang 19 takes none); the C11
 * names take every integer the standard has.
 *
 * Values referenced: [C17] and [C23] 7.17.7.5 paragraphs 1 and 2 (the
 * operations are for the integer atomic types except atomic_bool, and add and
 * subtract for atomic pointers), [C23] 6.2.5 (the bit-precise types are
 * integer types); the GCC user documentation of the __atomic_ and __sync_
 * builtins, and the code GCC 14 makes for them on a pointer (the value is
 * added as it is, without scaling).
 */
static struct fe_expr *
builtin_atomic_fetch(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	const struct fe_type *base)
{
	struct fe_expr *node;
	struct fe_expr *converted;
	const struct fe_type *pointee;
	uint64_t size;
	int is_gnu;
	int is_pointer;
	int is_integer;
	int is_complete;
	int is_narrow;
	int status;

	is_pointer = 0;
	if (base->kind == FE_TY_POINTER)
		is_pointer = 1;

	is_integer = fe_type_is_integer(base);
	if (base->kind == FE_TY_BOOL)
		is_integer = 0;

	/* Only an integer or a pointer is a fetch operation's object. */
	if (is_integer == 0 && is_pointer == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "the object of '%s' is not an integer or a pointer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The GNU spellings write the object even when it is const, which is warned about. */
	is_gnu = atomic_is_gnu_name(call->name);
	if (is_gnu != 0)
		atomic_check_writable(ctx, call, 0);

	/* Of the C11 operations, only add and subtract change a pointer. */
	if (is_pointer != 0 &&
	    is_gnu == 0 &&
	    call->builtin != FE_BUILTIN_ATOMIC_FETCH_ADD &&
	    call->builtin != FE_BUILTIN_ATOMIC_FETCH_SUB) {
		zc_error(ctx->diag, &call->args[0]->loc, "'%s' cannot change a pointer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The object is accessed by one instruction; a C11 name also takes an integer of 16 bytes, through the library. */
	size = fe_type_size(ctx, base, &call->loc);
	if (size != 1 && size != 2 && size != 4 && size != 8 && (size != 16 || is_gnu != 0)) {
		zc_error(ctx->diag, &call->args[0]->loc, "'%s' needs an object that is accessed by one instruction", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The GNU spellings are for the integers that fill their bytes. */
	is_narrow = atomic_bitint_is_narrow(base, size);
	if (is_gnu != 0 && is_narrow != 0) {
		atomic_refuse_narrow(ctx, call, base);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/*
	 * A GNU name adds the value to a pointer as it is, in bytes.  A C11 name
	 * moves it by the size of what it points to, which has to be known.
	 */
	if (is_pointer != 0 && is_gnu != 0) {
		converted = atomic_gnu_operand(ctx, call, ctx->ptrdiff_type, 1);
	} else if (is_gnu != 0) {
		converted = atomic_gnu_operand(ctx, call, base, 0);
	} else if (is_pointer != 0) {
		pointee = base->base;
		is_complete = fe_type_is_complete(pointee);
		if (pointee->kind == FE_TY_VOID || pointee->kind == FE_TY_FUNCTION || is_complete == 0) {
			zc_error(ctx->diag, &call->args[0]->loc, "the object of '%s' points to a type without a size", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		converted = convert_integer_argument(ctx, call, 1, ctx->ptrdiff_type);
	} else {
		converted = convert_integer_argument(ctx, call, 1, base);
	}

	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->args[1] = converted;

	/* The order is the last argument. */
	status = atomic_order_arguments(ctx, call, 2, 1);
	if (status != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The result is the value the object had. */
	call->type = base;
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/* Reports a GNU operation on a bit-precise object that does not fill its bytes. */
static void
atomic_refuse_narrow(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	const struct fe_type *base)
{
	const char *prefix;

	/* Names the type the way it is declared. */
	prefix = "";
	if (base->kind == FE_TY_UBITINT)
		prefix = "unsigned ";

	zc_error(ctx->diag, &call->args[0]->loc, "the object of '%s' is %s_BitInt(%u), which does not fill its bytes; the operations of <stdatomic.h> take it", call->name, prefix, base->bit_width);
}

/*
 * Converts the operand of a GNU fetch operation to type: the converted argument, or NULL after a diagnostic.
 *
 * An arithmetic value is converted.  A pointer is converted too, with a
 * warning when the object is an integer, since a pointer object counts it in
 * bytes.
 */
static struct fe_expr *
atomic_gnu_operand(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	const struct fe_type *type,
	int is_pointer_object)
{
	struct fe_expr *argument;
	struct fe_expr *converted;
	int is_arithmetic;

	/* Only a number or a pointer is an operand. */
	argument = call->args[1];
	is_arithmetic = fe_type_is_arithmetic(argument->type);
	if (is_arithmetic == 0 && argument->type->kind != FE_TY_POINTER) {
		zc_error(ctx->diag, &argument->loc, "the argument of '%s' is not an integer", call->name);
		return NULL;
	}

	/* A pointer given to an integer object is a mix worth a warning. */
	if (argument->type->kind == FE_TY_POINTER && is_pointer_object == 0)
		zc_warning(ctx->diag, &argument->loc, "argument %u of '%s' mixes an integer and a pointer", 2U, call->name);

	/* Succeeded: the operand of the wanted type. */
	converted = fe_sema_convert(ctx, argument, type);
	return converted;
}

/* Reports whether the name is one of the GNU spellings of the atomic builtins: __atomic_ or __sync_. */
static int
atomic_is_gnu_name(
	const char *name)
{
	int different;

	different = strncmp(name, "__atomic_", 9);
	if (different == 0)
		return 1;

	different = strncmp(name, "__sync_", 7);
	if (different == 0)
		return 1;

	/* The name is a C11 one, __zcc_atomic_. */
	return 0;
}

/*
 * Turns a GNU compare-exchange (p, e, d, weak, success, failure) into the strong or the weak compare-exchange (p, e, d, success, failure): 0, or -1 after a diagnostic.
 *
 * A constant weak flag of 0 selects the strong form and any other constant the
 * weak form, and the flag is dropped from the arguments.  A flag that is not
 * an integer constant selects the strong form, which never fails without a
 * cause, and stays as a sixth argument that the code evaluates and drops.
 *
 * Values referenced: the GCC user documentation "Built-in Functions for
 * Memory Model Aware Atomic Operations" (the fourth argument says whether the
 * exchange is weak).
 */
static int
builtin_atomic_select_cmpxchg(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_const constant;
	struct fe_expr *weak;
	int is_scalar;
	int is_integer;
	int status;

	/* The flag is a scalar. */
	weak = call->args[3];
	is_scalar = fe_type_is_scalar(weak->type);
	if (is_scalar == 0) {
		zc_error(ctx->diag, &weak->loc, "the weak argument of '%s' is not a scalar", call->name);
		return -1;
	}

	/* An integer constant chooses the form; any other flag is kept to be evaluated. */
	status = 0;
	is_integer = fe_type_is_integer(weak->type);
	if (is_integer != 0)
		status = fe_const_eval(ctx, weak, FE_CONST_INTEGRAL, &constant);

	if (status < 0)
		return -1;

	/* The two orders move up and the flag goes after them, out of the way. */
	call->args[3] = call->args[4];
	call->args[4] = call->args[5];
	call->args[5] = weak;

	call->builtin = FE_BUILTIN_ATOMIC_CMPXCHG_STRONG;
	if (status == 1 && constant.kind == FE_CONST_INT) {
		call->arg_count = 5;
		if (constant.bits != 0 || constant.bits_high != 0)
			call->builtin = FE_BUILTIN_ATOMIC_CMPXCHG_WEAK;
	}

	/* Succeeded: the call has the arguments of the C11 form. */
	return 0;
}

/*
 * Types the __zcc_atomic builtins of <stdatomic.h> and their GNU spellings.
 *
 * The first argument is a pointer to the object, an atomic one or not.  The
 * result is the type of the object without its qualifiers, void for store
 * and the fences, and _Bool for compare-exchange.  The GNU spellings that
 * write a const object or a const expected value are warned about.
 *
 * Values referenced: [C17] 7.17.7 (the generic functions of <stdatomic.h>),
 * 7.17.4 (fences).
 */
static struct fe_expr *
builtin_atomic(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	struct fe_expr *converted;
	const struct fe_type *base;
	const struct fe_type *expected_base;
	unsigned value_index;
	unsigned order_index;
	unsigned order_count;
	int is_compare;
	int is_gnu;
	int status;

	/* The size query is a constant, and a fence has only an order. */
	if (call->builtin == FE_BUILTIN_ATOMIC_IS_LOCK_FREE) {
		node = builtin_atomic_fold_lock_free(ctx, call);
		return node;
	}

	if (call->builtin == FE_BUILTIN_ATOMIC_THREAD_FENCE || call->builtin == FE_BUILTIN_ATOMIC_SIGNAL_FENCE) {
		status = atomic_order_arguments(ctx, call, 0, 1);
		if (status != 0) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		call->type = ctx->basic[FE_TY_VOID];
		call->is_lvalue = 0;
		return call;
	}

	/* Every other operation names the object by a pointer. */
	base = atomic_pointee(ctx, call, 0);
	if (base == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The fetch operations have their own rules for the object and the value. */
	if ((call->builtin >= FE_BUILTIN_ATOMIC_FETCH_ADD && call->builtin <= FE_BUILTIN_ATOMIC_FETCH_XOR) ||
	    (call->builtin >= FE_BUILTIN_ATOMIC_ADD_FETCH && call->builtin <= FE_BUILTIN_ATOMIC_XOR_FETCH) ||
	    call->builtin == FE_BUILTIN_ATOMIC_FETCH_NAND ||
	    call->builtin == FE_BUILTIN_ATOMIC_NAND_FETCH) {
		node = builtin_atomic_fetch(ctx, call, base);
		return node;
	}

	/* A GNU operation other than a load writes the object, and a compare-exchange its expected value too. */
	is_gnu = atomic_is_gnu_name(call->name);
	if (is_gnu != 0) {
		if (call->builtin != FE_BUILTIN_ATOMIC_LOAD)
			atomic_check_writable(ctx, call, 0);

		if (call->builtin == FE_BUILTIN_ATOMIC_CMPXCHG_N)
			atomic_check_writable(ctx, call, 1);
	}

	/* The GNU compare-exchange becomes the strong or the weak one by its flag. */
	if (call->builtin == FE_BUILTIN_ATOMIC_CMPXCHG_N) {
		status = builtin_atomic_select_cmpxchg(ctx, call);
		if (status != 0) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* Where the value and the orders are, and what the result is, by operation. */
	is_compare = 0;
	value_index = 0;
	order_index = 1;
	order_count = 1;
	if (call->builtin == FE_BUILTIN_ATOMIC_STORE || call->builtin == FE_BUILTIN_ATOMIC_EXCHANGE) {
		value_index = 1;
		order_index = 2;
	} else if (call->builtin != FE_BUILTIN_ATOMIC_LOAD) {
		is_compare = 1;
		value_index = 2;
		order_index = 3;
		order_count = 2;
	}

	/* A compare-exchange also names the expected value by a pointer to an object of the same type. */
	if (is_compare != 0) {
		expected_base = atomic_pointee(ctx, call, 1);
		if (expected_base == NULL) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		status = fe_type_compatible_unqualified(expected_base, base);
		if (status == 0) {
			zc_error(ctx->diag, &call->args[1]->loc, "the expected value of '%s' does not have the type of the object", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* The value to store, exchange or install. */
	if (value_index != 0) {
		converted = atomic_value_argument(ctx, call, value_index, base);
		if (converted == NULL) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		call->args[value_index] = converted;
	}

	/* The orders are the arguments after the value. */
	status = atomic_order_arguments(ctx, call, order_index, order_count);
	if (status != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The type of the result. */
	call->type = base;
	if (call->builtin == FE_BUILTIN_ATOMIC_STORE)
		call->type = ctx->basic[FE_TY_VOID];
	else if (is_compare != 0)
		call->type = ctx->basic[FE_TY_BOOL];

	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types an operation of the __sync_ family and turns the call into the atomic operation that does it.
 *
 * The object is an integer or a pointer of 1, 2, 4 or 8 bytes, and not a
 * bit-precise integer that does not fill them.  A name with a size takes it
 * as a volatile unsigned integer of that many bytes, whatever the pointer's
 * type, and its result has that type.  Arguments beyond the ones the
 * operation needs are typed and then dropped without being evaluated, as GCC
 * does.
 *
 * Values referenced: the GCC user documentation "Legacy __sync Built-in
 * Functions for Atomic Memory Access".
 */
static struct fe_expr *
builtin_sync(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	const struct sync_entry *sync;
	const struct fe_type *base;
	struct fe_expr **args;
	struct fe_expr *node;
	struct fe_expr *converted;
	enum fe_type_kind kind;
	uint64_t object_size;
	unsigned size;
	unsigned needed;
	unsigned index;
	int is_integer;
	int is_narrow;
	int failed;
	int status;

	/* The name says which operation and, with a suffix, which size; the arguments are typed first. */
	sync = sync_find(call->name, &size);
	failed = type_arguments(ctx, call, 1);
	if (failed != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* synchronize is a fence with no argument at all. */
	if (sync->operation == FE_BUILTIN_ATOMIC_THREAD_FENCE) {
		if (call->arg_count != 0) {
			zc_error(ctx->diag, &call->loc, "'%s' takes %u argument(s), not %u", call->name, 0U, call->arg_count);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		args = zc_arena_alloc(&ctx->arena, sizeof(*args), sizeof(*args));
		args[0] = atomic_int_node(ctx, call, sync->order);
		call->args = args;
		call->arg_count = 1;
		call->builtin = sync->operation;
		node = builtin_atomic(ctx, call);
		return node;
	}

	/* The object and the values of the operation have to be there. */
	needed = 1 + sync->value_count;
	if (call->arg_count < needed) {
		zc_error(ctx->diag, &call->loc, "'%s' takes at least %u argument(s), not %u", call->name, needed, call->arg_count);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* A name with a size works on an unsigned integer of that many bytes. */
	if (size == 1 || size == 2 || size == 4 || size == 8) {
		kind = FE_TY_UCHAR;
		if (size == 2)
			kind = FE_TY_USHORT;

		if (size == 4)
			kind = FE_TY_UINT;

		/* 8 bytes are unsigned long where long has 8 bytes, unsigned long long where it has 4. */
		if (size == 8) {
			kind = FE_TY_ULLONG;
			if (ctx->target->size[ZC_CT_LONG] == 8)
				kind = FE_TY_ULONG;
		}

		status = atomic_access_as(ctx, call, kind);
		if (status != 0) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* The object is named by a pointer. */
	base = atomic_pointee(ctx, call, 0);
	if (base == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* It is an integer or a pointer. */
	is_integer = fe_type_is_integer(base);
	if (is_integer == 0 && base->kind != FE_TY_POINTER) {
		zc_error(ctx->diag, &call->args[0]->loc, "the object of '%s' is not an integer or a pointer", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* It is accessed by one instruction; there is no operation of 16 bytes. */
	object_size = fe_type_size(ctx, base, &call->loc);
	if (size == 16 ||
	    (object_size != 1 &&
	     object_size != 2 &&
	     object_size != 4 &&
	     object_size != 8)) {
		zc_error(ctx->diag, &call->args[0]->loc, "'%s' needs an object that is accessed by one instruction", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* An integer has to fill its bytes, which a bit-precise one need not do. */
	is_narrow = atomic_bitint_is_narrow(base, object_size);
	if (is_narrow != 0) {
		atomic_refuse_narrow(ctx, call, base);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The call keeps the arguments the operation takes, with room for an order. */
	args = zc_arena_alloc(&ctx->arena, 3 * sizeof(*args), sizeof(*args));
	for (index = 0;
	     index < needed;
	     index++)
		args[index] = call->args[index];

	call->args = args;
	call->builtin = sync->operation;

	/* A compare-and-swap is typed here: both values are converted to the object's type. */
	if (sync->operation == FE_BUILTIN_SYNC_BOOL_CAS || sync->operation == FE_BUILTIN_SYNC_VAL_CAS) {
		call->arg_count = 3;
		atomic_check_writable(ctx, call, 0);
		for (index = 1;
		     index < 3;
		     index++) {
			converted = atomic_value_argument(ctx, call, index, base);
			if (converted == NULL)
				failed = 1;
			else
				call->args[index] = converted;
		}

		if (failed != 0) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		/* The bool form says whether it swapped, the val form what the object held. */
		call->type = base;
		if (sync->operation == FE_BUILTIN_SYNC_BOOL_CAS)
			call->type = ctx->basic[FE_TY_BOOL];

		call->is_lvalue = 0;
		return call;
	}

	/* The rest are atomic operations of (p, v, order); lock_release stores 0. */
	if (sync->value_count == 0)
		args[1] = atomic_int_node(ctx, call, 0);

	args[2] = atomic_int_node(ctx, call, sync->order);
	call->arg_count = 3;
	node = builtin_atomic(ctx, call);

	/* Succeeded: the typed atomic operation. */
	return node;
}

/* Makes an int constant node for an argument the program did not write. */
static struct fe_expr *
atomic_int_node(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	unsigned number)
{
	struct fe_expr *node;

	/* The constant takes the place of the call in diagnostics. */
	node = fe_expr_new(ctx, FE_E_INT, &call->loc);
	node->type = ctx->basic[FE_TY_INT];
	node->int_type = FE_ICT_INT;
	node->int_value = number;

	/* Succeeded: the constant. */
	return node;
}

/*
 * Warns when the object the pointer argument number index points to is const, since the operation writes it.
 *
 * The qualifier of an array is that of its elements.  An argument that is not
 * a pointer is reported where the object is typed.
 */
static void
atomic_check_writable(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	unsigned index)
{
	const struct fe_expr *argument;
	const struct fe_type *base;

	/* Only a pointer points to an object. */
	argument = call->args[index];
	if (argument->type->kind != FE_TY_POINTER)
		return;

	/* Finds the innermost element of the object. */
	base = argument->type->base;
	while (base->kind == FE_TY_ARRAY)
		base = base->base;

	/* The object is written all the same: the program is warned that it discards const. */
	if ((base->quals & FE_QUAL_CONST) != 0)
		zc_warning(ctx->diag, &argument->loc, "argument %u of '%s' discards the const qualifier of the pointed-to type", index + 1, call->name);
}

/*
 * Makes the first argument a pointer to a volatile unsigned integer of the given kind, as the sized __sync_ names and the flag builtins take their object: 0, or -1 after a diagnostic.
 *
 * Any pointer but one to a function is taken, void * and a pointer to an
 * incomplete type included.
 */
static int
atomic_access_as(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	enum fe_type_kind kind)
{
	struct fe_expr *argument;
	const struct fe_type *qualified;
	const struct fe_type *pointer;

	/* The argument has to point to an object. */
	argument = call->args[0];
	if (argument->type->kind != FE_TY_POINTER || argument->type->base->kind == FE_TY_FUNCTION) {
		zc_error(ctx->diag, &argument->loc, "argument %u of '%s' is not a pointer to an object", 1U, call->name);
		return -1;
	}

	/* The conversion drops a const, so it is warned about before. */
	atomic_check_writable(ctx, call, 0);

	/* Converts the pointer. */
	qualified = fe_type_qualified(ctx, ctx->basic[kind], FE_QUAL_VOLATILE);
	pointer = fe_type_pointer(ctx, qualified);
	call->args[0] = fe_sema_convert(ctx, argument, pointer);

	/* Succeeded: the object is accessed as that integer. */
	return 0;
}

/*
 * Types __atomic_test_and_set(p, order) and __atomic_clear(p, order), which work on one byte.
 *
 * A clear is a store of 0 with the order the program wrote; test_and_set
 * stays a builtin, whose result says whether the byte was not 0.
 *
 * Values referenced: the GCC user documentation "Built-in Functions for
 * Memory Model Aware Atomic Operations" (the object is a byte whose set value
 * the program does not rely on).
 */
static struct fe_expr *
builtin_atomic_flag(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr **args;
	struct fe_expr *node;
	int status;

	/* The object is one byte. */
	status = atomic_access_as(ctx, call, FE_TY_UCHAR);
	if (status != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* A clear becomes the atomic store of 0. */
	if (call->builtin == FE_BUILTIN_ATOMIC_CLEAR) {
		args = zc_arena_alloc(&ctx->arena, 3 * sizeof(*args), sizeof(*args));
		args[0] = call->args[0];
		args[1] = atomic_int_node(ctx, call, 0);
		args[2] = call->args[1];
		call->args = args;
		call->arg_count = 3;
		call->builtin = FE_BUILTIN_ATOMIC_STORE;
		node = builtin_atomic(ctx, call);
		return node;
	}

	/* The order of test_and_set. */
	status = atomic_order_arguments(ctx, call, 1, 1);
	if (status != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->type = ctx->basic[FE_TY_BOOL];
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Checks the pointer argument number index of a GNU generic form and gives the size of what it points to: 0, or -1 after a diagnostic.
 *
 * A generic form moves the bytes of the object, so an array is taken as well.
 * The object, argument 0, has to have a complete type; the other pointers
 * may also be void *, which leaves *size as the caller set it.
 */
static int
atomic_memory_pointee(
	struct fe_ctx *ctx,
	const struct fe_expr *call,
	unsigned index,
	uint64_t *size)
{
	const struct fe_expr *argument;
	const struct fe_type *base;
	int is_variable;
	int is_complete;

	/* The argument has to be a pointer. */
	argument = call->args[index];
	if (argument->type->kind != FE_TY_POINTER) {
		zc_error(ctx->diag, &argument->loc, "argument %u of '%s' is not a pointer to an object", index + 1, call->name);
		return -1;
	}

	/* A void * value holds the bytes of the object, whatever their number. */
	base = argument->type->base;
	if (index != 0 && base->kind == FE_TY_VOID)
		return 0;

	/* Otherwise it points to an object of a fixed size. */
	is_variable = fe_type_is_variably_modified(base);
	if (base->kind == FE_TY_VOID || base->kind == FE_TY_FUNCTION || is_variable != 0) {
		zc_error(ctx->diag, &argument->loc, "argument %u of '%s' does not point to an object that can be atomic", index + 1, call->name);
		return -1;
	}

	is_complete = fe_type_is_complete(base);
	if (is_complete == 0) {
		zc_error(ctx->diag, &argument->loc, "argument %u of '%s' points to an incomplete type", index + 1, call->name);
		return -1;
	}

	*size = fe_type_size(ctx, base, &call->loc);

	/* Succeeded: the size of what the pointer points to. */
	return 0;
}

/*
 * Types __atomic_load(p, out, order), __atomic_store(p, in, order), __atomic_exchange(p, in, out, order) and __atomic_compare_exchange(p, expected, desired, weak, success, failure).
 *
 * The values move through pointers to objects of the size of the object, of
 * any type, as GCC takes them.  The result is void, or _Bool for
 * compare-exchange.
 *
 * Values referenced: the GCC user documentation "Built-in Functions for
 * Memory Model Aware Atomic Operations" (the generic forms).
 */
static struct fe_expr *
builtin_atomic_memory(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	uint64_t object_size;
	uint64_t size;
	unsigned pointer_count;
	unsigned order_count;
	unsigned index;
	int is_compare;
	int status;

	/* How many pointers and orders the form takes. */
	is_compare = 0;
	if (call->builtin == FE_BUILTIN_ATOMIC_CMPXCHG_FROM)
		is_compare = 1;

	pointer_count = 2;
	order_count = 1;
	if (call->builtin == FE_BUILTIN_ATOMIC_EXCHANGE_TO)
		pointer_count = 3;

	if (is_compare != 0) {
		pointer_count = 3;
		order_count = 2;
	}

	/* The object, which has a size. */
	object_size = 0;
	status = atomic_memory_pointee(ctx, call, 0, &object_size);
	if (status != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	if (object_size == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "argument %u of '%s' does not point to an object that can be atomic", 1U, call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The other pointers point to values of the same size. */
	for (index = 1;
	     index < pointer_count;
	     index++) {
		size = object_size;
		status = atomic_memory_pointee(ctx, call, index, &size);
		if (status != 0) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		if (size != object_size) {
			zc_error(ctx->diag, &call->args[index]->loc, "argument %u of '%s' points to an object of another size", index + 1, call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* A const object or value that the operation writes is warned about. */
	if (call->builtin != FE_BUILTIN_ATOMIC_LOAD_TO)
		atomic_check_writable(ctx, call, 0);

	if (call->builtin == FE_BUILTIN_ATOMIC_LOAD_TO || is_compare != 0)
		atomic_check_writable(ctx, call, 1);

	if (call->builtin == FE_BUILTIN_ATOMIC_EXCHANGE_TO)
		atomic_check_writable(ctx, call, 2);

	/* The weak flag is handled as for the _n form; the builtin stays the generic one. */
	if (is_compare != 0) {
		status = builtin_atomic_select_cmpxchg(ctx, call);
		if (status != 0) {
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}

		call->builtin = FE_BUILTIN_ATOMIC_CMPXCHG_FROM;
	}

	/* The orders follow the pointers. */
	status = atomic_order_arguments(ctx, call, pointer_count, order_count);
	if (status != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->type = ctx->basic[FE_TY_VOID];
	if (is_compare != 0)
		call->type = ctx->basic[FE_TY_BOOL];

	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Makes the shape of the object an atomic builtin works on: its size, its alignment and how its value is moved.
 *
 * Values referenced: the sizes of the integers of the three targets (1, 2,
 * 4 and 8 bytes are accessed by one instruction, any other size goes through
 * the library, and so does a structure, a union or an array less aligned than
 * its size) and [C17] 6.2.5 paragraph 27 (an atomic object is aligned at
 * least to its size when the size is a power of two the hardware handles).
 */
static void
atomic_shape_of(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	const struct fe_type *type,
	struct atomic_shape *shape)
{
	const struct fe_type *object;
	int is_float;
	int different;

	memset(shape, 0, sizeof(*shape));
	shape->type = type;
	shape->size = fe_type_size(gen->ctx, type, &call->loc);
	shape->natural_align = fe_type_align(gen->ctx, type);
	shape->align = shape->natural_align;
	shape->ir_type = fe_type_ir(gen->ctx, type);
	if (shape->ir_type == IR_BLK)
		shape->is_block = 1;

	is_float = 0;
	if (type->kind == FE_TY_FLOAT || type->kind == FE_TY_DOUBLE || type->kind == FE_TY_LDOUBLE)
		is_float = 1;

	/* The sizes of the integers have an integer of the same width. */
	switch (shape->size) {
	case 1:
		shape->integer_type = IR_I8;
		break;

	case 2:
		shape->integer_type = IR_I16;
		break;

	case 4:
		shape->integer_type = IR_I32;
		break;

	case 8:
		shape->integer_type = IR_I64;
		break;

	default:
		break;
	}

	/*
	 * An instruction needs an object aligned to its size.  The alignment is
	 * that of the type the pointer names, _Atomic included, so every operation
	 * on an object named by one type takes the same way.  The __sync_ names are
	 * instructions by definition: they look at the size alone, which their
	 * typing checked, and the caller answers for the alignment.
	 */
	object = call->args[0]->type->base;
	shape->is_lock_free = fe_type_atomic_is_inline(gen->ctx, object, shape->size);
	different = strncmp(call->name, "__sync_", 7);
	if (different == 0)
		shape->is_lock_free = 1;

	/* A temporary that holds such an object is aligned to its size. */
	if (shape->is_lock_free != 0 && shape->align < shape->size)
		shape->align = (unsigned)shape->size;

	/* An integer or a pointer is its own integer; the others pass through memory. */
	if (shape->is_lock_free != 0 && is_float == 0 && shape->is_block == 0)
		shape->is_direct = 1;
}

/* Opens a block when the code after a jump has none. */
static void
atomic_open_block(
	struct fe_irgen *gen)
{
	struct ir_block *block;

	/* The builder has no block after a terminator. */
	if (gen->builder.block == NULL) {
		block = ir_block_new(gen->func);
		ir_builder_set_block(&gen->builder, block);
	}
}

/* Makes the value of an expression that has none. */
static void
atomic_set_none(
	struct fe_value *value)
{
	/* Nothing is held. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_VALUE_NONE;
	value->type = IR_VOID;
}

/* Makes a scalar value. */
static void
atomic_set_scalar(
	struct fe_value *value,
	enum ir_type type,
	struct ir_operand operand)
{
	/* The operand holds the value in the IR type. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_VALUE_SCALAR;
	value->type = type;
	value->operand = operand;
}

/* Returns the address an address value stands for: its base moved by its offset. */
static struct ir_operand
atomic_address_of(
	struct fe_irgen *gen,
	const struct fe_value *address)
{
	struct ir_operand operand;
	enum ir_type pointer_type;
	ir_vreg sum;

	/* No offset: the base is the address. */
	operand = address->operand;
	if (address->offset == 0)
		return operand;

	/* Otherwise the sum is a register of its own. */
	pointer_type = ir_pointer_type(gen->module);
	sum = ir_emit_binary(&gen->builder, IR_ADD, pointer_type, address->operand, ir_opd_imm((uint64_t)address->offset));
	operand = ir_opd_vreg(sum);

	/* Succeeded: the address. */
	return operand;
}

/* Makes a temporary the size of the object and returns its address. */
static struct ir_operand
atomic_temporary(
	struct fe_irgen *gen,
	const struct atomic_shape *shape)
{
	uint32_t slot;
	ir_vreg address;

	/* The temporary is a slot of the frame. */
	slot = ir_slot_new(gen->func, shape->size, shape->align, NULL);
	ir_slot_at(gen->func, slot)->scope = gen->builder.scope;
	address = ir_emit_slotaddr(&gen->builder, slot);

	/* Succeeded: the address of the slot. */
	return ir_opd_vreg(address);
}

/* Puts the value of an object into memory and returns where it is: the address of an aggregate, or a temporary that holds a scalar. */
static struct ir_operand
atomic_to_memory(
	struct fe_irgen *gen,
	const struct atomic_shape *shape,
	const struct fe_value *value)
{
	struct ir_operand address;

	/* An aggregate is in memory already. */
	if (shape->is_block != 0) {
		address = atomic_address_of(gen, value);
		return address;
	}

	/* A scalar is stored to a temporary. */
	address = atomic_temporary(gen, shape);
	ir_emit_store(&gen->builder, shape->ir_type, address, 0, value->operand, shape->natural_align, 0);

	/* Succeeded: the temporary. */
	return address;
}

/* Makes the value of an object that is in memory at address. */
static void
atomic_from_memory(
	struct fe_irgen *gen,
	const struct atomic_shape *shape,
	struct ir_operand address,
	struct fe_value *value)
{
	struct ir_operand canonical;
	ir_vreg loaded;

	/* An aggregate stays where it is, as an address. */
	if (shape->is_block != 0) {
		memset(value, 0, sizeof(*value));
		value->kind = FE_VALUE_ADDRESS;
		value->type = IR_BLK;
		value->operand = address;
		value->align = shape->align;
		return;
	}

	/* A scalar is loaded as the type it has. */
	loaded = ir_emit_load(&gen->builder, shape->ir_type, address, 0, shape->natural_align, 0);
	canonical = fe_irgen_bitint_canonical(gen, ir_opd_vreg(loaded), shape->type);
	atomic_set_scalar(value, shape->ir_type, canonical);
}

/*
 * Returns the value of an object of a size with an instruction as the integer of the same width.
 *
 * The IR has no cast of bits, so a floating value or an aggregate goes
 * through memory and is read again as an integer.
 */
static struct ir_operand
atomic_to_integer(
	struct fe_irgen *gen,
	const struct atomic_shape *shape,
	const struct fe_value *value)
{
	struct ir_operand address;
	ir_vreg integer;

	/* An integer or a pointer is the integer. */
	if (shape->is_direct != 0)
		return value->operand;

	/* The others are read from memory as an integer. */
	address = atomic_to_memory(gen, shape, value);
	integer = ir_emit_load(&gen->builder, shape->integer_type, address, 0, shape->natural_align, 0);

	/* Succeeded: the integer. */
	return ir_opd_vreg(integer);
}

/* Makes the value of an object from the integer of the same width. */
static void
atomic_from_integer(
	struct fe_irgen *gen,
	const struct atomic_shape *shape,
	struct ir_operand integer,
	struct fe_value *value)
{
	struct ir_operand address;
	struct ir_operand canonical;

	/* An integer or a pointer is the value. */
	if (shape->is_direct != 0) {
		canonical = fe_irgen_bitint_canonical(gen, integer, shape->type);
		atomic_set_scalar(value, shape->ir_type, canonical);
		return;
	}

	/* The others are written to a temporary as an integer and read as what they are. */
	address = atomic_temporary(gen, shape);
	ir_emit_store(&gen->builder, shape->integer_type, address, 0, integer, shape->natural_align, 0);
	atomic_from_memory(gen, shape, address, value);
}

/*
 * Calls a generic atomic function of the library and returns its truth result, or none for one without a result.
 *
 * Values referenced: the generic functions of the library take the size as a
 * size_t, the objects as pointers and the orders as int; compare-exchange
 * returns a _Bool, an I8 that is zero extended.
 */
static struct ir_operand
atomic_library_call(
	struct fe_irgen *gen,
	const char *name,
	unsigned count,
	const struct ir_operand *operands,
	const enum ir_type *types,
	int returns_bool)
{
	struct ir_call *call;
	uint32_t number;
	unsigned index;
	ir_vreg result;

	/* The library function is an undefined external symbol of the module. */
	number = ir_symbol_get(gen->module, name, IR_SYM_FUNCTION);
	call = ir_call_new(gen->module, count);
	call->callee = ir_opd_global(number, 0);
	call->arg_count = count;
	call->fixed_count = count;
	call->variadic = 0;
	call->unprototyped = 0;

	/* An int is sign extended and the rest are as wide as a pointer. */
	for (index = 0;
	     index < count;
	     index++) {
		call->args[index].value = operands[index];
		call->args[index].type = types[index];
		call->args[index].ext = IR_EXT_NONE;
		if (types[index] == IR_I32)
			call->args[index].ext = IR_EXT_SIGN;
	}

	call->ret_type = IR_VOID;
	call->ret_ext = IR_EXT_NONE;
	if (returns_bool != 0) {
		call->ret_type = IR_I8;
		call->ret_ext = IR_EXT_ZERO;
	}

	result = ir_emit_call(&gen->builder, call);
	if (returns_bool == 0)
		return ir_opd_none();

	/* Succeeded: the _Bool the function returned. */
	return ir_opd_vreg(result);
}

/*
 * Reads the memory order argument: the value 0 to 5 of a constant, or ATOMIC_ORDER_UNKNOWN for anything else.
 *
 * An order that is not a constant is evaluated, since it may have effects.
 */
static int
atomic_order_read(
	struct fe_irgen *gen,
	const struct fe_expr *expr,
	unsigned *raw)
{
	struct fe_const constant;
	struct fe_value discarded;
	int status;

	/* A constant in range is the order. */
	*raw = ATOMIC_ORDER_UNKNOWN;
	status = fe_const_eval(gen->ctx, expr, FE_CONST_INTEGRAL, &constant);
	if (status == 1 && constant.kind == FE_CONST_INT) {
		if (constant.bits <= 5 && constant.bits_high == 0)
			*raw = (unsigned)constant.bits;

		return 0;
	}

	/* Anything else is computed at run time, and the strongest order is used. */
	status = fe_irgen_rvalue(gen, expr, &discarded);
	if (status != 0)
		return -1;

	/* Succeeded: the order is not known. */
	return 0;
}

/*
 * Chooses the order the instruction uses for the order the program wrote.
 *
 * An order outside 0 to 5 and an order that has no meaning for the operation
 * (release or acq_rel for a load, acquire, consume or acq_rel for a store)
 * are read as seq_cst, which orders at least as much as any of them.
 *
 * Procedure referenced: [C17] 7.17.7.1 paragraph 2 (store: relaxed, release
 * or seq_cst), 7.17.7.2 paragraph 2 (load: relaxed, consume, acquire or
 * seq_cst), 7.17.3 (the order constants).
 */
static enum ir_memory_order
atomic_order_of(
	unsigned raw,
	enum atomic_order_use use)
{
	/* An order that was not a constant in range. */
	if (raw > 5)
		return IR_ORDER_SEQ_CST;

	/* A load cannot release. */
	if (use == ATOMIC_USE_LOAD && (raw == IR_ORDER_RELEASE || raw == IR_ORDER_ACQ_REL))
		return IR_ORDER_SEQ_CST;

	/* A store cannot acquire. */
	if (use == ATOMIC_USE_STORE && (raw == IR_ORDER_CONSUME || raw == IR_ORDER_ACQUIRE || raw == IR_ORDER_ACQ_REL))
		return IR_ORDER_SEQ_CST;

	/* Succeeded: the order the program wrote. */
	return (enum ir_memory_order)raw;
}

/*
 * Gives how much an order orders, so that a failure order can be compared with a success order.
 *
 * Procedure referenced: [C17] 7.17.7.4 paragraph 2 (the failure order shall
 * be no stronger than the success order).
 */
static int
atomic_order_rank(
	enum ir_memory_order order)
{
	/* The orders from the weakest to the strongest; release and consume are on the same step. */
	switch (order) {
	case IR_ORDER_RELAXED:
		return 0;

	case IR_ORDER_CONSUME:
	case IR_ORDER_RELEASE:
		return 1;

	case IR_ORDER_ACQUIRE:
		return 2;

	case IR_ORDER_ACQ_REL:
		return 3;

	default:
		break;
	}

	/* seq_cst. */
	return 4;
}

/* Generates __zcc_atomic_load(p, order). */
static int
irgen_atomic_load(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value pointer;
	struct atomic_shape shape;
	struct ir_operand operands[4];
	enum ir_type types[4];
	const struct fe_type *base;
	enum ir_memory_order order;
	struct ir_operand temporary;
	unsigned raw;
	ir_vreg loaded;
	int status;

	/* The pointer first, then the order. */
	status = fe_irgen_rvalue(gen, call->args[0], &pointer);
	if (status != 0)
		return -1;

	status = atomic_order_read(gen, call->args[1], &raw);
	if (status != 0)
		return -1;

	base = call->args[0]->type->base->unqualified;
	atomic_shape_of(gen, call, base, &shape);
	order = atomic_order_of(raw, ATOMIC_USE_LOAD);
	atomic_open_block(gen);

	/* A size with an instruction is read by it, as an integer. */
	if (shape.is_lock_free != 0) {
		loaded = ir_emit_atomic_load(&gen->builder, shape.integer_type, pointer.operand, order);
		atomic_from_integer(gen, &shape, ir_opd_vreg(loaded), value);
		return 0;
	}

	/* Any other size is read by the library into a temporary. */
	temporary = atomic_temporary(gen, &shape);
	operands[0] = ir_opd_imm(shape.size);
	types[0] = ir_pointer_type(gen->module);
	operands[1] = pointer.operand;
	types[1] = types[0];
	operands[2] = temporary;
	types[2] = types[0];
	operands[3] = ir_opd_imm(order);
	types[3] = IR_I32;
	atomic_library_call(gen, "__atomic_load", 4, operands, types, 0);
	atomic_from_memory(gen, &shape, temporary, value);

	/* Succeeded: the value the object held. */
	return 0;
}

/*
 * Generates __zcc_atomic_store(p, v, order) and __zcc_atomic_exchange(p, v, order).
 *
 * The exchange is a store whose result is the old value.
 */
static int
irgen_atomic_store(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value pointer;
	struct fe_value desired;
	struct atomic_shape shape;
	struct ir_operand operands[5];
	enum ir_type types[5];
	const struct fe_type *base;
	enum ir_memory_order order;
	struct ir_operand temporary;
	struct ir_operand source;
	struct ir_operand integer;
	unsigned raw;
	unsigned count;
	ir_vreg old;
	int is_exchange;
	int status;

	is_exchange = 0;
	if (call->builtin == FE_BUILTIN_ATOMIC_EXCHANGE)
		is_exchange = 1;

	/* The pointer, the value, then the order. */
	status = fe_irgen_rvalue(gen, call->args[0], &pointer);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[1], &desired);
	if (status != 0)
		return -1;

	status = atomic_order_read(gen, call->args[2], &raw);
	if (status != 0)
		return -1;

	base = call->args[0]->type->base->unqualified;
	atomic_shape_of(gen, call, base, &shape);
	if (is_exchange != 0)
		order = atomic_order_of(raw, ATOMIC_USE_ANY);
	else
		order = atomic_order_of(raw, ATOMIC_USE_STORE);

	atomic_open_block(gen);

	/* A size with an instruction is written by it, as an integer. */
	if (shape.is_lock_free != 0) {
		integer = atomic_to_integer(gen, &shape, &desired);
		if (is_exchange == 0) {
			ir_emit_atomic_store(&gen->builder, shape.integer_type, pointer.operand, integer, order);
			atomic_set_none(value);
			return 0;
		}

		old = ir_emit_atomic_rmw(&gen->builder, IR_RMW_XCHG, shape.integer_type, pointer.operand, integer, order);
		atomic_from_integer(gen, &shape, ir_opd_vreg(old), value);
		return 0;
	}

	/* Any other size goes through the library, which reads the new value from memory. */
	source = atomic_to_memory(gen, &shape, &desired);
	types[0] = ir_pointer_type(gen->module);
	operands[0] = ir_opd_imm(shape.size);
	operands[1] = pointer.operand;
	types[1] = types[0];
	operands[2] = source;
	types[2] = types[0];
	count = 4;
	if (is_exchange != 0) {
		temporary = atomic_temporary(gen, &shape);
		operands[3] = temporary;
		types[3] = types[0];
		count = 5;
	}

	operands[count - 1] = ir_opd_imm(order);
	types[count - 1] = IR_I32;
	if (is_exchange == 0) {
		atomic_library_call(gen, "__atomic_store", count, operands, types, 0);
		atomic_set_none(value);
		return 0;
	}

	atomic_library_call(gen, "__atomic_exchange", count, operands, types, 0);
	atomic_from_memory(gen, &shape, temporary, value);

	/* Succeeded: the value the object held. */
	return 0;
}

/*
 * Generates __zcc_atomic_compare_exchange_strong and _weak (p, e, v, success, failure).
 *
 * The weak form is the strong one: no exchange fails without a cause.
 *
 * Procedure referenced: [C17] 7.17.7.4 paragraphs 2 and 4.
 */
static int
irgen_atomic_compare_exchange(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value pointer;
	struct fe_value expected;
	struct fe_value desired;
	struct fe_value discarded;
	struct atomic_shape shape;
	struct ir_operand operands[6];
	enum ir_type types[6];
	const struct fe_type *base;
	enum ir_memory_order success;
	enum ir_memory_order failure;
	struct ir_operand source;
	struct ir_operand integer;
	struct ir_operand outcome;
	unsigned success_raw;
	unsigned failure_raw;
	int status;

	/* The pointer, the expected value's pointer, the value and the two orders. */
	status = fe_irgen_rvalue(gen, call->args[0], &pointer);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[1], &expected);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[2], &desired);
	if (status != 0)
		return -1;

	status = atomic_order_read(gen, call->args[3], &success_raw);
	if (status != 0)
		return -1;

	status = atomic_order_read(gen, call->args[4], &failure_raw);
	if (status != 0)
		return -1;

	/* A weak flag that is not a constant is evaluated for its effects only. */
	if (call->arg_count > 5) {
		status = fe_irgen_rvalue(gen, call->args[5], &discarded);
		if (status != 0)
			return -1;
	}

	base = call->args[0]->type->base->unqualified;
	atomic_shape_of(gen, call, base, &shape);
	atomic_compare_orders(success_raw, failure_raw, &success, &failure);
	atomic_open_block(gen);

	/* A size with an instruction exchanges by it, as an integer. */
	if (shape.is_lock_free != 0) {
		integer = atomic_to_integer(gen, &shape, &desired);
		outcome = atomic_exchange_expected(gen, &shape, call->args[1], pointer.operand, expected.operand, integer, success, failure);
		atomic_set_scalar(value, IR_I8, outcome);
		return 0;
	}

	/* Any other size goes through the library, which reads the new value from memory. */
	source = atomic_to_memory(gen, &shape, &desired);
	types[0] = ir_pointer_type(gen->module);
	operands[0] = ir_opd_imm(shape.size);
	operands[1] = pointer.operand;
	types[1] = types[0];
	operands[2] = expected.operand;
	types[2] = types[0];
	operands[3] = source;
	types[3] = types[0];
	operands[4] = ir_opd_imm(success);
	types[4] = IR_I32;
	operands[5] = ir_opd_imm(failure);
	types[5] = IR_I32;
	outcome = atomic_library_call(gen, "__atomic_compare_exchange", 6, operands, types, 1);
	atomic_set_scalar(value, IR_I8, outcome);

	/* Succeeded: whether the object was replaced. */
	return 0;
}

/*
 * Generates __zcc_atomic_fetch_add, _sub, _and, _or and _xor (p, v, order): one read-modify-write instruction whose result is the old value.
 *
 * The GNU op_fetch forms are the same instruction followed by the operation on
 * the old value and the argument, which is the new value of the object.
 *
 * Under a C11 name a pointer object moves by whole elements, so the value is
 * multiplied by the size of what it points to; a GNU name adds it as it is.
 * The nand forms have no instruction and loop on a compare-exchange.  So does
 * every operation on an integer of 16 bytes, and an add or a subtract on a
 * bit-precise integer that does not fill its bytes, whose sum wraps at the
 * width of the type and not where the instruction's does.
 *
 * Procedure referenced: [C17] 7.17.7.5 paragraph 2 (the value is added to,
 * subtracted from, or combined with the object by the operator of the C
 * language).
 */
static int
irgen_atomic_fetch(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value pointer;
	struct fe_value operand;
	struct atomic_shape shape;
	const struct fe_type *base;
	struct ir_operand delta;
	struct ir_operand canonical;
	enum ir_memory_order order;
	enum ir_rmw_op operation;
	enum ir_op new_op;
	uint64_t element_size;
	unsigned raw;
	ir_vreg old;
	ir_vreg scaled;
	ir_vreg updated;
	int is_gnu;
	int is_new;
	int is_narrow;
	int status;

	/* The pointer, the value, then the order. */
	status = fe_irgen_rvalue(gen, call->args[0], &pointer);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[1], &operand);
	if (status != 0)
		return -1;

	status = atomic_order_read(gen, call->args[2], &raw);
	if (status != 0)
		return -1;

	base = call->args[0]->type->base->unqualified;
	atomic_shape_of(gen, call, base, &shape);
	order = atomic_order_of(raw, ATOMIC_USE_ANY);
	atomic_open_block(gen);

	/* nand is a loop of its own. */
	if (call->builtin == FE_BUILTIN_ATOMIC_FETCH_NAND || call->builtin == FE_BUILTIN_ATOMIC_NAND_FETCH) {
		is_new = 0;
		if (call->builtin == FE_BUILTIN_ATOMIC_NAND_FETCH)
			is_new = 1;

		irgen_atomic_loop(gen, &shape, pointer.operand, operand.operand, IR_AND, 1, order, is_new, value);
		return 0;
	}

	/* The instruction is chosen by the operation, and new_op is the operation that gives the new value. */
	operation = IR_RMW_ADD;
	is_new = 0;
	new_op = IR_ADD;
	switch (call->builtin) {
	case FE_BUILTIN_ATOMIC_FETCH_SUB:
		operation = IR_RMW_SUB;
		new_op = IR_SUB;
		break;

	case FE_BUILTIN_ATOMIC_FETCH_AND:
		operation = IR_RMW_AND;
		new_op = IR_AND;
		break;

	case FE_BUILTIN_ATOMIC_FETCH_OR:
		operation = IR_RMW_OR;
		new_op = IR_OR;
		break;

	case FE_BUILTIN_ATOMIC_FETCH_XOR:
		operation = IR_RMW_XOR;
		new_op = IR_XOR;
		break;

	case FE_BUILTIN_ATOMIC_ADD_FETCH:
		is_new = 1;
		break;

	case FE_BUILTIN_ATOMIC_SUB_FETCH:
		operation = IR_RMW_SUB;
		new_op = IR_SUB;
		is_new = 1;
		break;

	case FE_BUILTIN_ATOMIC_AND_FETCH:
		operation = IR_RMW_AND;
		new_op = IR_AND;
		is_new = 1;
		break;

	case FE_BUILTIN_ATOMIC_OR_FETCH:
		operation = IR_RMW_OR;
		new_op = IR_OR;
		is_new = 1;
		break;

	case FE_BUILTIN_ATOMIC_XOR_FETCH:
		operation = IR_RMW_XOR;
		new_op = IR_XOR;
		is_new = 1;
		break;

	default:
		break;
	}

	/* Under a C11 name a pointer moves by the size of what it points to. */
	delta = operand.operand;
	is_gnu = atomic_is_gnu_name(call->name);
	if (base->kind == FE_TY_POINTER && is_gnu == 0) {
		element_size = fe_type_size(gen->ctx, base->base, &call->loc);
		if (element_size != 1) {
			scaled = ir_emit_binary(&gen->builder, IR_MUL, shape.ir_type, operand.operand, ir_opd_imm(element_size));
			delta = ir_opd_vreg(scaled);
		}
	}

	/* An object no instruction changes to the right value is changed by the loop. */
	is_narrow = atomic_bitint_is_narrow(base, shape.size);
	if (shape.is_lock_free == 0 || (is_narrow != 0 && (new_op == IR_ADD || new_op == IR_SUB))) {
		irgen_atomic_loop(gen, &shape, pointer.operand, delta, new_op, 0, order, is_new, value);
		return 0;
	}

	old = ir_emit_atomic_rmw(&gen->builder, operation, shape.ir_type, pointer.operand, delta, order);

	/* The op_fetch forms apply the operation once more to the old value, which gives the value the object now has. */
	if (is_new != 0) {
		updated = ir_emit_binary(&gen->builder, new_op, shape.ir_type, ir_opd_vreg(old), delta);
		atomic_set_scalar(value, shape.ir_type, ir_opd_vreg(updated));
		return 0;
	}

	canonical = fe_irgen_bitint_canonical(gen, ir_opd_vreg(old), base);
	atomic_set_scalar(value, shape.ir_type, canonical);

	/* Succeeded: the value the object had. */
	return 0;
}

/*
 * Generates __zcc_atomic_thread_fence(order) and __zcc_atomic_signal_fence(order).
 *
 * Procedure referenced: [C17] 7.17.4.1 and 7.17.4.2 (a fence of the given
 * order; a signal fence orders against a signal handler of the same thread
 * only).
 */
static int
irgen_atomic_fence(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	enum ir_memory_order order;
	unsigned raw;
	int is_signal;
	int status;

	is_signal = 0;
	if (call->builtin == FE_BUILTIN_ATOMIC_SIGNAL_FENCE)
		is_signal = 1;

	/* Every order has a meaning for a fence. */
	status = atomic_order_read(gen, call->args[0], &raw);
	if (status != 0)
		return -1;

	order = atomic_order_of(raw, ATOMIC_USE_ANY);
	atomic_open_block(gen);
	ir_emit_fence(&gen->builder, order, is_signal);
	atomic_set_none(value);

	/* Succeeded: the fence is emitted. */
	return 0;
}

/* Generates an atomic builtin by its kind. */
static int
irgen_atomic(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	int status;

	/* Each group of operations has its own generation. */
	switch (call->builtin) {
	case FE_BUILTIN_ATOMIC_LOAD:
		status = irgen_atomic_load(gen, call, value);
		break;

	case FE_BUILTIN_ATOMIC_STORE:
	case FE_BUILTIN_ATOMIC_EXCHANGE:
		status = irgen_atomic_store(gen, call, value);
		break;

	case FE_BUILTIN_ATOMIC_CMPXCHG_STRONG:
	case FE_BUILTIN_ATOMIC_CMPXCHG_WEAK:
		status = irgen_atomic_compare_exchange(gen, call, value);
		break;

	case FE_BUILTIN_ATOMIC_LOAD_TO:
	case FE_BUILTIN_ATOMIC_STORE_FROM:
	case FE_BUILTIN_ATOMIC_EXCHANGE_TO:
	case FE_BUILTIN_ATOMIC_CMPXCHG_FROM:
		status = irgen_atomic_memory(gen, call, value);
		break;

	case FE_BUILTIN_ATOMIC_TEST_AND_SET:
		status = irgen_atomic_flag(gen, call, value);
		break;

	case FE_BUILTIN_SYNC_BOOL_CAS:
	case FE_BUILTIN_SYNC_VAL_CAS:
		status = irgen_sync_compare_and_swap(gen, call, value);
		break;

	case FE_BUILTIN_ATOMIC_THREAD_FENCE:
	case FE_BUILTIN_ATOMIC_SIGNAL_FENCE:
		status = irgen_atomic_fence(gen, call, value);
		break;

	default:
		status = irgen_atomic_fetch(gen, call, value);
		break;
	}

	/* Reports whether the builtin was generated. */
	if (status != 0)
		return -1;

	/* Succeeded: the value of the builtin. */
	return 0;
}

/*
 * Chooses the orders of a compare-exchange from the two the program wrote.
 *
 * Procedure referenced: [C17] 7.17.7.4 paragraph 2 (the failure order is a
 * load's and no stronger than the success order); a pair that breaks this is
 * read as seq_cst for both.
 */
static void
atomic_compare_orders(
	unsigned success_raw,
	unsigned failure_raw,
	enum ir_memory_order *success,
	enum ir_memory_order *failure)
{
	int success_rank;
	int failure_rank;

	/* A failure is a load, which cannot release. */
	*success = atomic_order_of(success_raw, ATOMIC_USE_ANY);
	*failure = atomic_order_of(failure_raw, ATOMIC_USE_LOAD);

	/* A failure that orders more than the success is read as seq_cst for both. */
	failure_rank = atomic_order_rank(*failure);
	success_rank = atomic_order_rank(*success);
	if (failure_rank > success_rank) {
		*success = IR_ORDER_SEQ_CST;
		*failure = IR_ORDER_SEQ_CST;
	}
}

/*
 * Generates a fetch operation by a compare-exchange loop: the object becomes the operation done on what it held and the operand.
 *
 * operation is IR_ADD, IR_SUB, IR_AND, IR_OR or IR_XOR; with is_inverted the
 * bits of its result are inverted, which makes nand of IR_AND.  The new value
 * is brought to the form its type has in memory, so that a bit-precise
 * object wraps at its width.  The value of the builtin is the old one or,
 * when is_new, the new one.
 *
 * The first read is relaxed, since the exchange that succeeds gives the order
 * the program asked for; a failed one reads the value to try again with.
 */
static void
irgen_atomic_loop(
	struct fe_irgen *gen,
	const struct atomic_shape *shape,
	struct ir_operand object,
	struct ir_operand operand,
	enum ir_op operation,
	int is_inverted,
	enum ir_memory_order order,
	int is_new,
	struct fe_value *value)
{
	struct ir_block *head;
	struct ir_block *done;
	struct ir_operand temporary;
	struct ir_operand old;
	struct ir_operand updated;
	struct ir_operand exchanged;
	ir_vreg loaded;
	ir_vreg computed;

	/* The expected value of the loop is kept in a temporary that the exchange rewrites. */
	temporary = atomic_temporary(gen, shape);
	atomic_loop_load(gen, shape, object, temporary);

	/* Loops until the object still holds the value the new one was made from. */
	head = ir_block_new(gen->func);
	done = ir_block_new(gen->func);
	ir_emit_br(&gen->builder, head);
	ir_builder_set_block(&gen->builder, head);
	loaded = ir_emit_load(&gen->builder, shape->ir_type, temporary, 0, shape->natural_align, 0);
	old = fe_irgen_bitint_canonical(gen, ir_opd_vreg(loaded), shape->type);

	/* Computes the new value. */
	computed = ir_emit_binary(&gen->builder, operation, shape->ir_type, old, operand);
	if (is_inverted != 0)
		computed = ir_emit_unary(&gen->builder, IR_NOT, shape->ir_type, ir_opd_vreg(computed));

	updated = fe_irgen_bitint_canonical(gen, ir_opd_vreg(computed), shape->type);

	/* Puts it in the object, or goes round again. */
	exchanged = atomic_loop_exchange(gen, shape, object, temporary, updated, order, IR_ORDER_RELAXED);
	ir_emit_cbr(&gen->builder, exchanged, done, head);
	ir_builder_set_block(&gen->builder, done);

	/* The value of the builtin is the one before or the one after. */
	if (is_new != 0)
		atomic_set_scalar(value, shape->ir_type, updated);
	else
		atomic_set_scalar(value, shape->ir_type, old);
}

/* Copies what the object of a compare-exchange loop holds to the temporary, by an instruction or by the library. */
static void
atomic_loop_load(
	struct fe_irgen *gen,
	const struct atomic_shape *shape,
	struct ir_operand object,
	struct ir_operand temporary)
{
	struct ir_operand operands[4];
	enum ir_type types[4];
	ir_vreg first;

	/* A size with an instruction is read by it. */
	if (shape->is_lock_free != 0) {
		first = ir_emit_atomic_load(&gen->builder, shape->integer_type, object, IR_ORDER_RELAXED);
		ir_emit_store(&gen->builder, shape->integer_type, temporary, 0, ir_opd_vreg(first), shape->natural_align, 0);
		return;
	}

	/* The library takes the size, the object, where the value goes and the order. */
	types[0] = ir_pointer_type(gen->module);
	operands[0] = ir_opd_imm(shape->size);
	types[1] = types[0];
	operands[1] = object;
	types[2] = types[0];
	operands[2] = temporary;
	types[3] = IR_I32;
	operands[3] = ir_opd_imm(IR_ORDER_RELAXED);
	atomic_library_call(gen, "__atomic_load", 4, operands, types, 0);
}

/*
 * Exchanges a scalar object for updated when it holds what the temporary does, by an instruction or by the library.
 *
 * Returns whether it did, as an int.  The temporary, one
 * atomic_temporary made, gets what a failed exchange saw.
 */
static struct ir_operand
atomic_loop_exchange(
	struct fe_irgen *gen,
	const struct atomic_shape *shape,
	struct ir_operand object,
	struct ir_operand temporary,
	struct ir_operand updated,
	enum ir_memory_order success,
	enum ir_memory_order failure)
{
	struct ir_operand operands[6];
	struct ir_operand desired;
	struct ir_operand outcome;
	enum ir_type types[6];
	ir_vreg exchanged;
	ir_vreg widened;

	/* A size with an instruction is exchanged by it. */
	if (shape->is_lock_free != 0) {
		exchanged = ir_emit_cmpxchg(&gen->builder, shape->integer_type, object, temporary, updated, success, failure);
		return ir_opd_vreg(exchanged);
	}

	/* The library reads the new value from memory. */
	desired = atomic_temporary(gen, shape);
	ir_emit_store(&gen->builder, shape->ir_type, desired, 0, updated, shape->natural_align, 0);
	types[0] = ir_pointer_type(gen->module);
	operands[0] = ir_opd_imm(shape->size);
	types[1] = types[0];
	operands[1] = object;
	types[2] = types[0];
	operands[2] = temporary;
	types[3] = types[0];
	operands[3] = desired;
	types[4] = IR_I32;
	operands[4] = ir_opd_imm(success);
	types[5] = IR_I32;
	operands[5] = ir_opd_imm(failure);
	outcome = atomic_library_call(gen, "__atomic_compare_exchange", 6, operands, types, 1);

	/* The _Bool the library gave is widened to the int a branch tests. */
	widened = ir_emit_convert(&gen->builder, IR_ZEXT, IR_I32, IR_I8, outcome);

	/* Succeeded: whether the object was exchanged. */
	return ir_opd_vreg(widened);
}

/*
 * Generates __sync_bool_compare_and_swap and __sync_val_compare_and_swap (p, old, new): a seq_cst compare-exchange.
 *
 * The val form gives what the object held, which the exchange leaves in the
 * temporary of the expected value when it fails.
 */
static int
irgen_sync_compare_and_swap(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value pointer;
	struct fe_value expected;
	struct fe_value desired;
	struct atomic_shape shape;
	const struct fe_type *base;
	struct ir_operand temporary;
	struct ir_operand replacement;
	struct ir_operand exchanged;
	ir_vreg truth;
	int status;

	/* The pointer, the expected value and the new one. */
	status = fe_irgen_rvalue(gen, call->args[0], &pointer);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[1], &expected);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[2], &desired);
	if (status != 0)
		return -1;

	base = call->args[0]->type->base->unqualified;
	atomic_shape_of(gen, call, base, &shape);
	atomic_open_block(gen);

	/* The exchange takes the expected value in memory; the new one is an integer or a pointer. */
	temporary = atomic_to_memory(gen, &shape, &expected);
	replacement = desired.operand;
	exchanged = atomic_loop_exchange(gen, &shape, pointer.operand, temporary, replacement, IR_ORDER_SEQ_CST, IR_ORDER_SEQ_CST);
	if (call->builtin == FE_BUILTIN_SYNC_VAL_CAS) {
		atomic_from_memory(gen, &shape, temporary, value);
		return 0;
	}

	truth = ir_emit_convert(&gen->builder, IR_TRUNC, IR_I8, IR_I32, exchanged);
	atomic_set_scalar(value, IR_I8, ir_opd_vreg(truth));

	/* Succeeded: whether the object was replaced. */
	return 0;
}

/* Generates __atomic_test_and_set(p, order): the byte is exchanged with 1 and the value says whether it was not 0. */
static int
irgen_atomic_flag(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value pointer;
	enum ir_memory_order order;
	unsigned raw;
	ir_vreg old;
	ir_vreg set;
	ir_vreg truth;
	int status;

	/* The pointer, then the order. */
	status = fe_irgen_rvalue(gen, call->args[0], &pointer);
	if (status != 0)
		return -1;

	status = atomic_order_read(gen, call->args[1], &raw);
	if (status != 0)
		return -1;

	order = atomic_order_of(raw, ATOMIC_USE_ANY);
	atomic_open_block(gen);

	/* The old byte is compared with 0 to make the _Bool. */
	old = ir_emit_atomic_rmw(&gen->builder, IR_RMW_XCHG, IR_I8, pointer.operand, ir_opd_imm(1), order);
	set = ir_emit_compare(&gen->builder, IR_ICMP, IR_NE, IR_I8, ir_opd_vreg(old), ir_opd_imm(0));
	truth = ir_emit_convert(&gen->builder, IR_TRUNC, IR_I8, IR_I32, ir_opd_vreg(set));
	atomic_set_scalar(value, IR_I8, ir_opd_vreg(truth));

	/* Succeeded: whether the byte was set already. */
	return 0;
}

/*
 * Generates a GNU generic form: __atomic_load, _store, _exchange or _compare_exchange, which move the values through pointers.
 *
 * A size with an instruction moves the value as the integer of that width;
 * any other size calls the generic function of the library with the pointers
 * as they are.
 */
static int
irgen_atomic_memory(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value pointers[3];
	struct fe_value discarded;
	struct atomic_shape shape;
	const struct fe_type *base;
	enum ir_memory_order orders[2];
	unsigned raw[2];
	unsigned pointer_count;
	unsigned order_count;
	unsigned index;
	int status;

	/* How many pointers and orders the form takes, as typed. */
	pointer_count = 2;
	order_count = 1;
	if (call->builtin == FE_BUILTIN_ATOMIC_EXCHANGE_TO)
		pointer_count = 3;

	if (call->builtin == FE_BUILTIN_ATOMIC_CMPXCHG_FROM) {
		pointer_count = 3;
		order_count = 2;
	}

	/* The pointers, then the orders. */
	for (index = 0;
	     index < pointer_count;
	     index++) {
		status = fe_irgen_rvalue(gen, call->args[index], &pointers[index]);
		if (status != 0)
			return -1;
	}

	for (index = 0;
	     index < order_count;
	     index++) {
		status = atomic_order_read(gen, call->args[pointer_count + index], &raw[index]);
		if (status != 0)
			return -1;
	}

	/* A weak flag that is not a constant is evaluated for its effects only. */
	if (call->builtin == FE_BUILTIN_ATOMIC_CMPXCHG_FROM && call->arg_count > 5) {
		status = fe_irgen_rvalue(gen, call->args[5], &discarded);
		if (status != 0)
			return -1;
	}

	/* The orders are those the operation can have. */
	if (call->builtin == FE_BUILTIN_ATOMIC_CMPXCHG_FROM)
		atomic_compare_orders(raw[0], raw[1], &orders[0], &orders[1]);
	else if (call->builtin == FE_BUILTIN_ATOMIC_LOAD_TO)
		orders[0] = atomic_order_of(raw[0], ATOMIC_USE_LOAD);
	else if (call->builtin == FE_BUILTIN_ATOMIC_STORE_FROM)
		orders[0] = atomic_order_of(raw[0], ATOMIC_USE_STORE);
	else
		orders[0] = atomic_order_of(raw[0], ATOMIC_USE_ANY);

	base = call->args[0]->type->base->unqualified;
	atomic_shape_of(gen, call, base, &shape);
	atomic_open_block(gen);
	atomic_set_none(value);

	/* The size decides between the instruction and the library. */
	if (shape.is_lock_free != 0)
		irgen_atomic_memory_inline(gen, call, &shape, pointers, orders, value);
	else
		irgen_atomic_memory_call(gen, call, &shape, pointers, orders, value);

	/* Succeeded: the values have been moved. */
	return 0;
}

/*
 * Moves the values of a generic form by an atomic instruction, as integers of the object's width.
 */
static void
irgen_atomic_memory_inline(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	const struct atomic_shape *shape,
	const struct fe_value *pointers,
	const enum ir_memory_order *orders,
	struct fe_value *value)
{
	struct ir_operand object;
	struct ir_operand integer;
	struct ir_operand outcome;
	ir_vreg loaded;
	ir_vreg old;

	/* The object is named by the first pointer. */
	object = pointers[0].operand;

	/* Chooses by the operation. */
	switch (call->builtin) {
	case FE_BUILTIN_ATOMIC_LOAD_TO:
		loaded = ir_emit_atomic_load(&gen->builder, shape->integer_type, object, orders[0]);
		atomic_memory_store(gen, shape, call->args[1], pointers[1].operand, ir_opd_vreg(loaded));
		break;

	case FE_BUILTIN_ATOMIC_STORE_FROM:
		integer = atomic_memory_load(gen, shape, call->args[1], pointers[1].operand);
		ir_emit_atomic_store(&gen->builder, shape->integer_type, object, integer, orders[0]);
		break;

	case FE_BUILTIN_ATOMIC_EXCHANGE_TO:
		integer = atomic_memory_load(gen, shape, call->args[1], pointers[1].operand);
		old = ir_emit_atomic_rmw(&gen->builder, IR_RMW_XCHG, shape->integer_type, object, integer, orders[0]);
		atomic_memory_store(gen, shape, call->args[2], pointers[2].operand, ir_opd_vreg(old));
		break;

	default:
		/* compare-exchange reads the new value and hands the expected one over. */
		integer = atomic_memory_load(gen, shape, call->args[2], pointers[2].operand);
		outcome = atomic_exchange_expected(gen, shape, call->args[1], object, pointers[1].operand, integer, orders[0], orders[1]);
		atomic_set_scalar(value, IR_I8, outcome);
		break;
	}
}

/*
 * Generates a compare-exchange by an instruction and returns the _Bool of whether it exchanged.
 *
 * argument is the pointer to the expected value as the program wrote it, and
 * expected its address.  The instruction reads and writes the expected value
 * as one integer of the object's size, so it is passed where it is only when
 * it is as aligned as that and not volatile.  Any other goes through a
 * temporary that is written back only when the exchange fails: a successful
 * one writes nothing to the expected value.
 */
static struct ir_operand
atomic_exchange_expected(
	struct fe_irgen *gen,
	const struct atomic_shape *shape,
	const struct fe_expr *argument,
	struct ir_operand object,
	struct ir_operand expected,
	struct ir_operand desired,
	enum ir_memory_order success,
	enum ir_memory_order failure)
{
	struct ir_block *failed;
	struct ir_block *done;
	struct ir_operand place;
	struct ir_operand observed;
	unsigned align;
	unsigned flags;
	int is_copied;
	ir_vreg loaded;
	ir_vreg exchanged;
	ir_vreg truth;

	/* What is known of the memory decides whether the instruction may use it. */
	atomic_memory_access(gen, argument, &align, &flags);
	is_copied = 0;
	if (align < shape->size)
		is_copied = 1;
	else if (flags != 0)
		is_copied = 1;

	place = expected;
	if (is_copied != 0) {
		place = atomic_temporary(gen, shape);
		observed = atomic_memory_load(gen, shape, argument, expected);
		ir_emit_store(&gen->builder, shape->integer_type, place, 0, observed, (unsigned)shape->size, 0);
	}

	exchanged = ir_emit_cmpxchg(&gen->builder, shape->integer_type, object, place, desired, success, failure);

	/* The value a failed exchange saw goes back to the program's memory, which a successful one leaves alone. */
	if (is_copied != 0) {
		failed = ir_block_new(gen->func);
		done = ir_block_new(gen->func);
		ir_emit_cbr(&gen->builder, ir_opd_vreg(exchanged), done, failed);
		ir_builder_set_block(&gen->builder, failed);
		loaded = ir_emit_load(&gen->builder, shape->integer_type, place, 0, (unsigned)shape->size, 0);
		atomic_memory_store(gen, shape, argument, expected, ir_opd_vreg(loaded));
		ir_emit_br(&gen->builder, done);
		ir_builder_set_block(&gen->builder, done);
	}

	truth = ir_emit_convert(&gen->builder, IR_TRUNC, IR_I8, IR_I32, ir_opd_vreg(exchanged));

	/* Succeeded: whether the object was replaced. */
	return ir_opd_vreg(truth);
}

/*
 * Calls the generic function of the library for a generic form whose object has a size without an instruction.
 *
 * Values referenced: the functions take the size, then the pointers in the
 * order of the builtin, then the orders.
 */
static void
irgen_atomic_memory_call(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	const struct atomic_shape *shape,
	const struct fe_value *pointers,
	const enum ir_memory_order *orders,
	struct fe_value *value)
{
	struct ir_operand operands[6];
	enum ir_type types[6];
	enum ir_type pointer_type;
	struct ir_operand outcome;
	const char *name;
	unsigned pointer_count;
	unsigned order_count;
	unsigned count;
	unsigned index;
	int returns_bool;

	/* The function and its arguments, by the operation. */
	name = "__atomic_load";
	pointer_count = 2;
	order_count = 1;
	returns_bool = 0;
	if (call->builtin == FE_BUILTIN_ATOMIC_STORE_FROM) {
		name = "__atomic_store";
	} else if (call->builtin == FE_BUILTIN_ATOMIC_EXCHANGE_TO) {
		name = "__atomic_exchange";
		pointer_count = 3;
	} else if (call->builtin == FE_BUILTIN_ATOMIC_CMPXCHG_FROM) {
		name = "__atomic_compare_exchange";
		pointer_count = 3;
		order_count = 2;
		returns_bool = 1;
	}

	/* The size first, as a pointer-wide integer, then the pointers and the orders. */
	pointer_type = ir_pointer_type(gen->module);
	operands[0] = ir_opd_imm(shape->size);
	types[0] = pointer_type;
	count = 1;
	for (index = 0;
	     index < pointer_count;
	     index++) {
		operands[count] = pointers[index].operand;
		types[count] = pointer_type;
		count++;
	}

	for (index = 0;
	     index < order_count;
	     index++) {
		operands[count] = ir_opd_imm(orders[index]);
		types[count] = IR_I32;
		count++;
	}

	outcome = atomic_library_call(gen, name, count, operands, types, returns_bool);
	if (returns_bool != 0)
		atomic_set_scalar(value, IR_I8, outcome);
}

/* Gives the alignment and the access flags of the memory a generic form's pointer argument names. */
static void
atomic_memory_access(
	struct fe_irgen *gen,
	const struct fe_expr *argument,
	unsigned *align,
	unsigned *flags)
{
	const struct fe_type *base;

	/* Nothing is known of the alignment of memory named by void *. */
	base = argument->type->base;
	*align = 1;
	if (base->kind != FE_TY_VOID)
		*align = fe_type_align(gen->ctx, base);

	/* A volatile object, of an array its elements, is read and written as volatile. */
	while (base->kind == FE_TY_ARRAY)
		base = base->base;

	*flags = 0;
	if ((base->quals & FE_QUAL_VOLATILE) != 0)
		*flags = IR_FLAG_VOLATILE;
}

/* Reads the value of an argument's memory as the integer of the object's width. */
static struct ir_operand
atomic_memory_load(
	struct fe_irgen *gen,
	const struct atomic_shape *shape,
	const struct fe_expr *argument,
	struct ir_operand address)
{
	unsigned align;
	unsigned flags;
	ir_vreg integer;

	/* Reads it with the alignment and the volatility of the memory. */
	atomic_memory_access(gen, argument, &align, &flags);
	integer = ir_emit_load(&gen->builder, shape->integer_type, address, 0, align, flags);

	/* Succeeded: the integer. */
	return ir_opd_vreg(integer);
}

/* Writes an integer of the object's width to an argument's memory. */
static void
atomic_memory_store(
	struct fe_irgen *gen,
	const struct atomic_shape *shape,
	const struct fe_expr *argument,
	struct ir_operand address,
	struct ir_operand integer)
{
	unsigned align;
	unsigned flags;

	/* Writes it with the alignment and the volatility of the memory. */
	atomic_memory_access(gen, argument, &align, &flags);
	ir_emit_store(&gen->builder, shape->integer_type, address, 0, integer, align, flags);
}

/*
 * Finds the operation a __sync_ name stands for: the entry, or NULL for any other name.
 *
 * *size is the number of bytes a suffix _1, _2, _4, _8 or _16 names, and 0
 * for the plain name.  Every other name, such as a function of the
 * runtime that begins with __sync_, is not one of the family.
 */
static const struct sync_entry *
sync_find(
	const char *name,
	unsigned *size)
{
	const char *rest;
	const char *suffix;
	size_t count;
	size_t index;
	size_t length;
	unsigned number;
	int different;

	/* No size until a suffix names one. */
	*size = 0;

	/* Only a name that begins with __sync_ belongs to the family. */
	different = strncmp(name, "__sync_", 7);
	if (different != 0)
		return NULL;

	/* Compares what follows with each operation, plain or with a size. */
	rest = name + 7;
	count = sizeof(sync_table) / sizeof(sync_table[0]);
	for (index = 0;
	     index < count;
	     index++) {
		length = strlen(sync_table[index].name);
		different = strncmp(rest, sync_table[index].name, length);
		if (different != 0)
			continue;

		/* The plain name. */
		suffix = rest + length;
		if (*suffix == '\0')
			return &sync_table[index];

		/* The fence has no object whose size a suffix could name. */
		if (sync_table[index].operation == FE_BUILTIN_ATOMIC_THREAD_FENCE)
			continue;

		/* The name with a size. */
		number = sync_suffix_size(suffix);
		if (number != 0) {
			*size = number;
			return &sync_table[index];
		}
	}

	/* The name is none of the family. */
	return NULL;
}

/* Gives the number of bytes a suffix of a __sync_ name stands for: 1, 2, 4, 8 or 16, or 0 for any other suffix. */
static unsigned
sync_suffix_size(
	const char *suffix)
{
	int different;

	different = strcmp(suffix, "_1");
	if (different == 0)
		return 1;

	different = strcmp(suffix, "_2");
	if (different == 0)
		return 2;

	different = strcmp(suffix, "_4");
	if (different == 0)
		return 4;

	different = strcmp(suffix, "_8");
	if (different == 0)
		return 8;

	different = strcmp(suffix, "_16");
	if (different == 0)
		return 16;

	/* The suffix names no size. */
	return 0;
}

/* Tells whether a place is a function or an object with linkage: 1 or 0. */
static int
has_linkage_place(
	enum fe_entity_place place)
{
	/* The four places that have a symbol of the module to their name. */
	switch (place) {
	case FE_PLACE_EXTERNAL_FUNCTION:
	case FE_PLACE_EXTERNAL_OBJECT:
	case FE_PLACE_INTERNAL_FUNCTION:
	case FE_PLACE_INTERNAL_OBJECT:
		return 1;

	default:
		break;
	}

	/* Succeeded: the place has no linkage. */
	return 0;
}

/* Warns that an attribute is ignored on a name, unless the name is a system header's. */
static void
report_ignored_place(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *attribute,
	const char *name,
	int from_system)
{
	/* A system header's own words are not the program's to mend. */
	if (from_system != 0)
		return;

	zc_warning(ctx->diag, loc, "'%s' attribute is ignored on '%s'", attribute, name);
}
