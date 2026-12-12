/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stages of each operand, called in this process: preprocess (.c, .S),
 * compile (.c, .i) to assembly text, assemble to an object, then link the
 * objects (kept in memory unless -c) with the target's start files and
 * libraries.  -E, -S and -c stop early; -MD and -MMD write make
 * dependencies.  No temporary file is made.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "driver/ccd.h"
#include "lib/zc_obj.h"
#include "fe/fe.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"

ZC_STUB_STATIC static enum ccd_language operand_language(const struct ccd_operand *operand);
ZC_STUB_STATIC static int process_operand(const struct ccd_options *options, const struct ccd_target_paths *paths, const struct ccd_operand *operand, int single_file, struct zc_vec *link_objects, struct zc_diag *diag);
ZC_STUB_STATIC static struct pp_state *open_preprocessor(const struct ccd_options *options, const struct ccd_target_paths *paths, const char *path, enum ccd_language language, struct pp_options *pp_options, struct zc_diag *diag);
ZC_STUB_STATIC static int compile_to_assembly(const struct ccd_options *options, struct pp_state *pp, const char *path, struct zc_buf *assembly, struct zc_diag *diag);
ZC_STUB_STATIC static int assemble_text(const struct ccd_options *options, const char *name, const struct zc_buf *assembly, struct zc_obj *obj, struct zc_diag *diag);
ZC_STUB_STATIC static int write_object(const struct zc_obj *obj, const char *path, struct zc_diag *diag);
ZC_STUB_STATIC static int write_dependencies(const struct ccd_options *options, struct pp_state *pp, const char *source, const char *object_path, struct zc_diag *diag);
ZC_STUB_STATIC static char *output_name(const struct ccd_options *options, const char *source, const char *suffix, int single_file);
ZC_STUB_STATIC static int link_all(const struct ccd_options *options, const struct ccd_target_paths *paths, struct zc_vec *link_objects, struct zc_diag *diag);
ZC_STUB_STATIC static void verbose_line(const struct ccd_options *options, const char *format, ...);

/*
 * Processes every operand and links unless -c, -S or -E: 0 without errors, or 1.
 */
int
ccd_run(
	const struct ccd_options *options,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/*
 * Runs the driver as utility: the exit status (0, 1 for errors, 2 for usage errors).
 */
int
ccd_main(
	int argc,
	char **argv,
	enum ccd_utility utility)
{
	ZC_UNUSED_PARAMETER(argc);
	ZC_UNUSED_PARAMETER(argv);
	ZC_UNUSED_PARAMETER(utility);

	ZC_STUB();
	return 0;
}

/* Returns how an operand is treated: its -x, or its suffix. */
ZC_STUB_STATIC static enum ccd_language
operand_language(
	const struct ccd_operand *operand)
{
	ZC_UNUSED_PARAMETER(operand);

	ZC_STUB();
	return CCD_LANG_BY_SUFFIX;
}

/* 0 or -1. */
ZC_STUB_STATIC static int
process_operand(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	const struct ccd_operand *operand,
	int single_file,
	struct zc_vec *link_objects,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(paths);
	ZC_UNUSED_PARAMETER(operand);
	ZC_UNUSED_PARAMETER(single_file);
	ZC_UNUSED_PARAMETER(link_objects);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Opens the preprocessor over a source with the driver's paths, macros and mode. */
ZC_STUB_STATIC static struct pp_state *
open_preprocessor(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	const char *path,
	enum ccd_language language,
	struct pp_options *pp_options,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(paths);
	ZC_UNUSED_PARAMETER(path);
	ZC_UNUSED_PARAMETER(language);
	ZC_UNUSED_PARAMETER(pp_options);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return NULL;
}

/* Fe + opt + cg. */
ZC_STUB_STATIC static int
compile_to_assembly(
	const struct ccd_options *options,
	struct pp_state *pp,
	const char *path,
	struct zc_buf *assembly,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(path);
	ZC_UNUSED_PARAMETER(assembly);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Assembles assembly text into an object in memory. */
ZC_STUB_STATIC static int
assemble_text(
	const struct ccd_options *options,
	const char *name,
	const struct zc_buf *assembly,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(assembly);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Writes an object file atomically. */
ZC_STUB_STATIC static int
write_object(
	const struct zc_obj *obj,
	const char *path,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(path);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Writes the make dependencies of one source (-MD, -MMD) */
ZC_STUB_STATIC static int
write_dependencies(
	const struct ccd_options *options,
	struct pp_state *pp,
	const char *source,
	const char *object_path,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(pp);
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(object_path);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Malloc'd. */
ZC_STUB_STATIC static char *
output_name(
	const struct ccd_options *options,
	const char *source,
	const char *suffix,
	int single_file)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(suffix);
	ZC_UNUSED_PARAMETER(single_file);

	ZC_STUB();
	return NULL;
}

/* Links the objects and operands with the target's start files and libraries. */
ZC_STUB_STATIC static int
link_all(
	const struct ccd_options *options,
	const struct ccd_target_paths *paths,
	struct zc_vec *link_objects,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(paths);
	ZC_UNUSED_PARAMETER(link_objects);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/* Writes one line of the -v trace to stderr. */
ZC_STUB_STATIC static void
verbose_line(
	const struct ccd_options *options,
	const char *format,
	...)
{
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(format);

	ZC_STUB();
}
