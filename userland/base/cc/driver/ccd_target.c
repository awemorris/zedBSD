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
