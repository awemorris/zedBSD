/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The target's default paths under the sysroot: headers, start files, the
 * static and shared C library and the run-time loader, and the -l search.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"

/*
 * The strings of ccd_target_paths results ("<sysroot><path>").  Initialized
 * by the first call (ccd_path_arena_ready says whether it was) and freed by
 * ccd_target_paths_release when the driver ends; the options are const, so
 * their arena cannot hold them.
 */
static struct zc_arena ccd_path_arena;

/* 1 once ccd_path_arena is initialized, 0 before and after its release. */
static int ccd_path_arena_ready;

static const char *sysroot_path(const struct ccd_options *options, const char *path);
static int is_standard_library_name(const char *name);
static int find_in_directory(const char *directory, const char *name, int allow_shared, char **path);
static void add_feature_macro(struct pp_options *pp_options, const char *text);
static void remove_feature_macro(struct pp_options *pp_options, const char *name);

/*
 * The macros the CPU level and floating point features define.  An entry
 * applies to its architecture when every bit of required is set and none of
 * the bits of forbidden is.
 *
 * Values referenced: the macro names are GCC's i386 and m68k predefined
 * macros (__i486__, __i586__ with __pentium__, __i686__ with __pentiumpro__;
 * __mc68030__, __mc68040__, __HAVE_68881__).
 *
 * __ZCC_ATOMIC_*_LOCK_FREE is this compiler's own lock-free value of each
 * atomic integer type and pointer (C17 7.17.1: 2 when always lock-free, 1
 * when an object of the size goes through the library) of the i386, ppc32,
 * ppc64 and m68k targets.  It follows zc_target_atomic_inline_max: an i386
 * 386 does none of 1, 2, 4 and 8 bytes with its own instructions, a 486 up
 * to 4 and a 586 up to 8; ppc32 and m68k up to 4; ppc64 up to 8.  The GCC
 * names __GCC_ATOMIC_* and __GCC_HAVE_SYNC_* are not defined, although this
 * compiler has GCC's __atomic_* and __sync_* builtins: the C library's
 * headers read the values above.
 */
struct feature_macro {
	enum zc_arch arch;
	unsigned required;
	unsigned forbidden;
	const char *text;
};

static const struct feature_macro feature_macros[] = {
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, 0, "__i486__=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, 0, "__i486=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__i586__=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__i586=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__pentium__=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__pentium=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_686, 0, "__i686__=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_686, 0, "__i686=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_686, 0, "__pentiumpro__=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_686, 0, "__pentiumpro=1" },
	{ ZC_ARCH_M68K, 0, ZC_FEAT_M68K_040, "__mc68030__=1" },
	{ ZC_ARCH_M68K, 0, ZC_FEAT_M68K_040, "__mc68030=1" },
	{ ZC_ARCH_M68K, ZC_FEAT_M68K_040, 0, "__mc68040__=1" },
	{ ZC_ARCH_M68K, ZC_FEAT_M68K_040, 0, "__mc68040=1" },
	{ ZC_ARCH_M68K, ZC_FEAT_M68K_881, ZC_FEAT_SOFT_FLOAT | ZC_FEAT_M68K_040, "__HAVE_68881__=1" },
	{ ZC_ARCH_M68K, ZC_FEAT_M68K_040, ZC_FEAT_SOFT_FLOAT, "__HAVE_68881__=1" },
	{ ZC_ARCH_RISCV64, ZC_FEAT_SOFT_FLOAT, 0, "__riscv_float_abi_soft=1" },
	{ ZC_ARCH_I386, 0, ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "__ZCC_ATOMIC_BOOL_LOCK_FREE=1" },
	{ ZC_ARCH_I386, 0, ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "__ZCC_ATOMIC_CHAR_LOCK_FREE=1" },
	{ ZC_ARCH_I386, 0, ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "__ZCC_ATOMIC_CHAR16_T_LOCK_FREE=1" },
	{ ZC_ARCH_I386, 0, ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "__ZCC_ATOMIC_CHAR32_T_LOCK_FREE=1" },
	{ ZC_ARCH_I386, 0, ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "__ZCC_ATOMIC_WCHAR_T_LOCK_FREE=1" },
	{ ZC_ARCH_I386, 0, ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "__ZCC_ATOMIC_SHORT_LOCK_FREE=1" },
	{ ZC_ARCH_I386, 0, ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "__ZCC_ATOMIC_INT_LOCK_FREE=1" },
	{ ZC_ARCH_I386, 0, ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "__ZCC_ATOMIC_LONG_LOCK_FREE=1" },
	{ ZC_ARCH_I386, 0, ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "__ZCC_ATOMIC_LLONG_LOCK_FREE=1" },
	{ ZC_ARCH_I386, 0, ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "__ZCC_ATOMIC_POINTER_LOCK_FREE=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, ZC_FEAT_X86_586, "__ZCC_ATOMIC_BOOL_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, ZC_FEAT_X86_586, "__ZCC_ATOMIC_CHAR_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, ZC_FEAT_X86_586, "__ZCC_ATOMIC_CHAR16_T_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, ZC_FEAT_X86_586, "__ZCC_ATOMIC_CHAR32_T_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, ZC_FEAT_X86_586, "__ZCC_ATOMIC_WCHAR_T_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, ZC_FEAT_X86_586, "__ZCC_ATOMIC_SHORT_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, ZC_FEAT_X86_586, "__ZCC_ATOMIC_INT_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, ZC_FEAT_X86_586, "__ZCC_ATOMIC_LONG_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, ZC_FEAT_X86_586, "__ZCC_ATOMIC_LLONG_LOCK_FREE=1" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_486, ZC_FEAT_X86_586, "__ZCC_ATOMIC_POINTER_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__ZCC_ATOMIC_BOOL_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__ZCC_ATOMIC_CHAR_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__ZCC_ATOMIC_CHAR16_T_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__ZCC_ATOMIC_CHAR32_T_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__ZCC_ATOMIC_WCHAR_T_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__ZCC_ATOMIC_SHORT_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__ZCC_ATOMIC_INT_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__ZCC_ATOMIC_LONG_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__ZCC_ATOMIC_LLONG_LOCK_FREE=2" },
	{ ZC_ARCH_I386, ZC_FEAT_X86_586, 0, "__ZCC_ATOMIC_POINTER_LOCK_FREE=2" },
	{ ZC_ARCH_PPC32, 0, 0, "__ZCC_ATOMIC_BOOL_LOCK_FREE=2" },
	{ ZC_ARCH_PPC32, 0, 0, "__ZCC_ATOMIC_CHAR_LOCK_FREE=2" },
	{ ZC_ARCH_PPC32, 0, 0, "__ZCC_ATOMIC_CHAR16_T_LOCK_FREE=2" },
	{ ZC_ARCH_PPC32, 0, 0, "__ZCC_ATOMIC_CHAR32_T_LOCK_FREE=2" },
	{ ZC_ARCH_PPC32, 0, 0, "__ZCC_ATOMIC_WCHAR_T_LOCK_FREE=2" },
	{ ZC_ARCH_PPC32, 0, 0, "__ZCC_ATOMIC_SHORT_LOCK_FREE=2" },
	{ ZC_ARCH_PPC32, 0, 0, "__ZCC_ATOMIC_INT_LOCK_FREE=2" },
	{ ZC_ARCH_PPC32, 0, 0, "__ZCC_ATOMIC_LONG_LOCK_FREE=2" },
	{ ZC_ARCH_PPC32, 0, 0, "__ZCC_ATOMIC_LLONG_LOCK_FREE=1" },
	{ ZC_ARCH_PPC32, 0, 0, "__ZCC_ATOMIC_POINTER_LOCK_FREE=2" },
	{ ZC_ARCH_PPC64, 0, 0, "__ZCC_ATOMIC_BOOL_LOCK_FREE=2" },
	{ ZC_ARCH_PPC64, 0, 0, "__ZCC_ATOMIC_CHAR_LOCK_FREE=2" },
	{ ZC_ARCH_PPC64, 0, 0, "__ZCC_ATOMIC_CHAR16_T_LOCK_FREE=2" },
	{ ZC_ARCH_PPC64, 0, 0, "__ZCC_ATOMIC_CHAR32_T_LOCK_FREE=2" },
	{ ZC_ARCH_PPC64, 0, 0, "__ZCC_ATOMIC_WCHAR_T_LOCK_FREE=2" },
	{ ZC_ARCH_PPC64, 0, 0, "__ZCC_ATOMIC_SHORT_LOCK_FREE=2" },
	{ ZC_ARCH_PPC64, 0, 0, "__ZCC_ATOMIC_INT_LOCK_FREE=2" },
	{ ZC_ARCH_PPC64, 0, 0, "__ZCC_ATOMIC_LONG_LOCK_FREE=2" },
	{ ZC_ARCH_PPC64, 0, 0, "__ZCC_ATOMIC_LLONG_LOCK_FREE=2" },
	{ ZC_ARCH_PPC64, 0, 0, "__ZCC_ATOMIC_POINTER_LOCK_FREE=2" },
	{ ZC_ARCH_M68K, 0, 0, "__ZCC_ATOMIC_BOOL_LOCK_FREE=2" },
	{ ZC_ARCH_M68K, 0, 0, "__ZCC_ATOMIC_CHAR_LOCK_FREE=2" },
	{ ZC_ARCH_M68K, 0, 0, "__ZCC_ATOMIC_CHAR16_T_LOCK_FREE=2" },
	{ ZC_ARCH_M68K, 0, 0, "__ZCC_ATOMIC_CHAR32_T_LOCK_FREE=2" },
	{ ZC_ARCH_M68K, 0, 0, "__ZCC_ATOMIC_WCHAR_T_LOCK_FREE=2" },
	{ ZC_ARCH_M68K, 0, 0, "__ZCC_ATOMIC_SHORT_LOCK_FREE=2" },
	{ ZC_ARCH_M68K, 0, 0, "__ZCC_ATOMIC_INT_LOCK_FREE=2" },
	{ ZC_ARCH_M68K, 0, 0, "__ZCC_ATOMIC_LONG_LOCK_FREE=2" },
	{ ZC_ARCH_M68K, 0, 0, "__ZCC_ATOMIC_LLONG_LOCK_FREE=1" },
	{ ZC_ARCH_M68K, 0, 0, "__ZCC_ATOMIC_POINTER_LOCK_FREE=2" }
};

/*
 * Fills the target's include directory, library directories, start files, default libraries and interpreter under the sysroot.
 *
 * Values referenced: the platforms' sysroot makefiles (SYSROOT_INC is
 * /usr/include, SYSROOT_LIB is /usr/lib, libc.so is also in /lib) and the
 * kernel's EXEC_INTERP_PATH (/lib/ld.so).
 */
int
ccd_target_paths(
	const struct ccd_options *options,
	struct ccd_target_paths *paths)
{
	/* Starts every path empty so that a failure to fill one is visible. */
	memset(paths, 0, sizeof(*paths));

	/* The header directory and the two library directories. */
	paths->include_dir = sysroot_path(options, "/usr/include");
	paths->library_dirs[0] = sysroot_path(options, "/usr/lib");
	paths->library_dirs[1] = sysroot_path(options, "/lib");

	/* The start files of a static and of a dynamic program. */
	paths->crt_static = sysroot_path(options, "/usr/lib/crt0.o");
	paths->crt_dynamic = sysroot_path(options, "/usr/lib/crt1.o");

	/* The archives a static program links, in the order the linker reads them. */
	paths->static_libraries[0] = sysroot_path(options, "/usr/lib/libm.a");
	paths->static_libraries[1] = sysroot_path(options, "/usr/lib/libc.a");
	paths->static_libraries[2] = sysroot_path(options, "/usr/lib/libzedbsd-compiler-rt.a");

	/* The compiler runtime is the zedBSD archive; a sysroot that has no such archive (an older one) has the toolchain's copy. */
	paths->static_libraries[3] = sysroot_path(options, "/usr/lib/libzedbsd-builtins.a");
	if (zc_file_exists(paths->static_libraries[3]) == 0)
		paths->static_libraries[3] = sysroot_path(options, "/usr/lib/libclang_rt.builtins.a");

	/* The shared C library of a dynamic program. */
	paths->shared_libc = sysroot_path(options, "/usr/lib/libc.so");

	/* The run-time loader is a path inside the running system, so the sysroot is never put before it. */
	paths->interpreter = "/lib/ld.so";
	if (options->target != NULL)
		paths->interpreter = options->target->dynamic_linker;

	/* The stack a program asks for: 1 MiB. */
	paths->stack_size = 0x100000U;

	/* Succeeded: every path is filled. */
	return 0;
}

/*
 * Returns the platform's default target options.
 *
 * The text is the one the build gave in CCD_DEFAULT_MACHINE_FLAGS (the
 * platform's own --target, CPU level and floating point), or "" when it
 * gave none.
 */
const char *
ccd_default_machine_flags(void)
{
#if defined(CCD_DEFAULT_MACHINE_FLAGS)
	/* The build named the platform's options. */
	return CCD_DEFAULT_MACHINE_FLAGS;
#else
	/* No platform options: the target's own defaults decide. */
	return "";
#endif
}

/*
 * Tells whether a link for target may be dynamic by default: 1 or 0.
 *
 * The three 64-bit CPUs of the first release have the run-time loader and
 * the shared C library.  The other targets link statically until their
 * dynamic links exist; a target with no dynamic linker (m68k) never links
 * dynamically.
 */
int
ccd_target_has_dynamic_link(
	const struct zc_target *target)
{
	/* A target with no run-time loader has no dynamic link. */
	if (target == NULL)
		return 0;
	if (target->dynamic_linker == NULL)
		return 0;

	/* The 64-bit targets with a dynamic link today. */
	if (target->arch == ZC_ARCH_X86_64)
		return 1;
	if (target->arch == ZC_ARCH_ARM64)
		return 1;
	if (target->arch == ZC_ARCH_RISCV64)
		return 1;

	/* The others are static until their dynamic link is made. */
	return 0;
}

/*
 * Closes the implications between the CPU level bits of features.
 *
 * i386: a 686 has the 586 instructions and a 586 the 486's.  m68k: the
 * 68881/68882 coprocessor goes with a 68030 that uses hardware floating
 * point; a soft-float code or a 68040 (its FPU is inside) has none.
 */
unsigned
ccd_close_features(
	const struct zc_target *target,
	unsigned features)
{
	/* The i386 levels include the lower ones. */
	if (target->arch == ZC_ARCH_I386) {
		if ((features & ZC_FEAT_X86_686) != 0)
			features |= ZC_FEAT_X86_586;
		if ((features & ZC_FEAT_X86_586) != 0)
			features |= ZC_FEAT_X86_486;
	}

	/* The m68k coprocessor is there only for a 68030 with hardware floating point. */
	if (target->arch == ZC_ARCH_M68K) {
		if ((features & (ZC_FEAT_SOFT_FLOAT | ZC_FEAT_M68K_040)) != 0)
			features &= ~ZC_FEAT_M68K_881;
		else
			features |= ZC_FEAT_M68K_881;
	}

	/* The closed bits. */
	return features;
}

/*
 * Adds the macros that the CPU level bits of features define to pp_options.
 */
void
ccd_add_feature_macros(
	struct pp_options *pp_options,
	const struct zc_target *target,
	unsigned features)
{
	const struct feature_macro *entry;
	size_t index;

	/* A run with no target has no macros of its CPU. */
	if (target == NULL)
		return;

	/* Takes each table entry of the target's CPU whose bits are in force. */
	for (index = 0; index < ZC_COUNTOF(feature_macros); index++) {
		entry = &feature_macros[index];
		if (entry->arch != target->arch)
			continue;
		if ((features & entry->required) != entry->required)
			continue;
		if ((features & entry->forbidden) != 0)
			continue;
		add_feature_macro(pp_options, entry->text);
	}

	/* x86_64 code without the vector registers does not compute with SSE. */
	if (target->arch == ZC_ARCH_X86_64 && (features & ZC_FEAT_GENERAL_REGS_ONLY) != 0) {
		remove_feature_macro(pp_options, "__SSE_MATH__");
		remove_feature_macro(pp_options, "__SSE2_MATH__");
	}

	/* arm64 code without the floating-point registers has no floating point. */
	if (target->arch == ZC_ARCH_ARM64 && (features & ZC_FEAT_GENERAL_REGS_ONLY) != 0)
		remove_feature_macro(pp_options, "__ARM_FP");

	/* riscv64 code of the soft-float ABI has no floating-point register and passes no value in one. */
	if (target->arch == ZC_ARCH_RISCV64 && (features & ZC_FEAT_SOFT_FLOAT) != 0) {
		remove_feature_macro(pp_options, "__riscv_flen");
		remove_feature_macro(pp_options, "__riscv_float_abi_double");
	}
}

/*
 * Frees the strings of every ccd_target_paths result.
 */
void
ccd_target_paths_release(void)
{
	/* Nothing was made when no path was asked for. */
	if (ccd_path_arena_ready == 0)
		return;

	/* The strings go away together; a later call starts a new arena. */
	zc_arena_free(&ccd_path_arena);
	ccd_path_arena_ready = 0;
}

/*
 * Searches -L directories, then the target's, for a library name (-l name, or -l:file).
 *
 * A name that starts with a colon is the exact file name after it.  A
 * standard library name (c, m, pthread, rt, xnet) that no directory has
 * is satisfied by the C library every program already links: the result
 * is then 0 with *path NULL.
 */
int
ccd_find_library(
	const struct ccd_options *options,
	const char *name,
	int allow_shared,
	char **path)
{
	struct ccd_target_paths paths;
	const char *directory;
	size_t index;
	int found;
	int standard;

	/* The library directories of the sysroot, searched after the -L ones. */
	ccd_target_paths(options, &paths);

	/* Looks in the -L directories in the order given. */
	*path = NULL;
	for (index = 0; index < options->library_dirs.count; index++) {
		directory = *(const char *const *)zc_vec_at(&options->library_dirs, index);
		found = find_in_directory(directory, name, allow_shared, path);
		if (found != 0)
			return 0;
	}

	/* Looks in the target's own library directories. */
	for (index = 0; index < ZC_COUNTOF(paths.library_dirs); index++) {
		directory = paths.library_dirs[index];
		found = find_in_directory(directory, name, allow_shared, path);
		if (found != 0)
			return 0;
	}

	/* The C library is always linked, so its standard names need no file of their own. */
	standard = is_standard_library_name(name);
	if (standard != 0)
		return 0;

	/* No directory has it. */
	return ENOENT;
}

/* Returns "<sysroot><path>" in the path arena; a sysroot with trailing slashes loses them. */
static const char *
sysroot_path(
	const struct ccd_options *options,
	const char *path)
{
	const char *sysroot;
	size_t length;
	size_t path_length;
	char *result;

	/* The arena is made on first use. */
	if (ccd_path_arena_ready == 0) {
		zc_arena_init(&ccd_path_arena, 0);
		ccd_path_arena_ready = 1;
	}

	/* An unset sysroot is the running system's root. */
	sysroot = options->sysroot;
	if (sysroot == NULL)
		sysroot = "";

	/* The slashes at the end of the sysroot would double the one that starts path. */
	length = strlen(sysroot);
	while (length > 0 && sysroot[length - 1] == '/')
		length--;

	/* Joins the two parts. */
	path_length = strlen(path);
	result = zc_arena_alloc(&ccd_path_arena, length + path_length + 1, 1);
	memcpy(result, sysroot, length);
	memcpy(result + length, path, path_length + 1);

	/* The joined path. */
	return result;
}

/* Appends one predefined macro ("name=value", a static string) to pp_options. */
static void
add_feature_macro(
	struct pp_options *pp_options,
	const char *text)
{
	struct pp_define *define;

	/* The text stays valid for the life of the program, so it is not copied. */
	define = zc_vec_push(&pp_options->predefines);
	define->undefine = 0;
	define->text = text;
}

/* Adds the removal of a predefined macro of the target to pp_options. */
static void
remove_feature_macro(
	struct pp_options *pp_options,
	const char *name)
{
	struct pp_define *define;

	define = zc_vec_push(&pp_options->predefines);
	define->undefine = 1;
	define->text = name;
}

/* Tells whether name is one of the library names the C library satisfies: 1 or 0. */
static int
is_standard_library_name(
	const char *name)
{
	static const char *const standard_names[] = { "c", "m", "pthread", "rt", "xnet" };
	size_t index;
	int comparison;

	/* Compares with each name of the list. */
	for (index = 0; index < ZC_COUNTOF(standard_names); index++) {
		comparison = strcmp(name, standard_names[index]);
		if (comparison == 0)
			return 1;
	}

	/* Not a standard name. */
	return 0;
}

/* Looks for a library in one directory; 1 with a malloc'd path in *path, or 0. */
static int
find_in_directory(
	const char *directory,
	const char *name,
	int allow_shared,
	char **path)
{
	static const char *const suffixes[] = { ".so", ".a" };
	char *file_name;
	char *candidate;
	size_t length;
	size_t round;
	int exists;

	/* A leading colon names the file exactly, with no "lib" or suffix added. */
	if (name[0] == ':') {
		candidate = zc_path_join(directory, name + 1);
		exists = zc_file_exists(candidate);
		if (exists != 0) {
			*path = candidate;
			return 1;
		}
		free(candidate);
		return 0;
	}

	/* The shared object first (when allowed), then the archive. */
	length = strlen(name) + 8U;
	file_name = zc_xmalloc(length);
	for (round = 0; round < ZC_COUNTOF(suffixes); round++) {
		if (round == 0 && allow_shared == 0)
			continue;
		sprintf(file_name, "lib%s%s", name, suffixes[round]);
		candidate = zc_path_join(directory, file_name);
		exists = zc_file_exists(candidate);
		if (exists != 0) {
			free(file_name);
			*path = candidate;
			return 1;
		}
		free(candidate);
	}
	free(file_name);

	/* Neither file is there. */
	return 0;
}
