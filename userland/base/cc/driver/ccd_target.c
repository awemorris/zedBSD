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
 * their arena cannot hold them.  Marked ZC_STUB_STATIC until the paths
 * are built.
 */
ZC_STUB_STATIC static struct zc_arena ccd_path_arena;

/* 1 once ccd_path_arena is initialized, 0 before and after its release. */
ZC_STUB_STATIC static int ccd_path_arena_ready;

ZC_STUB_STATIC static int is_standard_library_name(const char *name);

/*
 * Fills the target's include directory, library directories, start files, default libraries and interpreter under the sysroot.
 */
int
ccd_target_paths(
	const struct ccd_options *options,
	struct ccd_target_paths *paths)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(paths);

	ZC_STUB();
	return 0;
}

/*
 * Frees the strings of every ccd_target_paths result.
 */
void
ccd_target_paths_release(void)
{
	ZC_STUB();
}

/*
 * Searches -L directories, then the target's, for a library name (-l name, or -l:file).
 */
int
ccd_find_library(
	const struct ccd_options *options,
	const char *name,
	int allow_shared,
	char **path)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(allow_shared);
	ZC_UNUSED_PARAMETER(path);

	ZC_STUB();
	return 0;
}

/* C, m, pthread, rt, xnet. */
ZC_STUB_STATIC static int
is_standard_library_name(
	const char *name)
{
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}
