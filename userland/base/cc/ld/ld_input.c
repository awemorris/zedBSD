/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The link's inputs: in-memory objects, object files, archives and shared
 * objects, classified by their first bytes, and archive members read
 * through the tree's shared archive reader.
 *
 * Only members named exactly "/", "//", "/SYM64/", "__.SYMDEF" or
 * "__.SYMDEF SORTED" are skipped as archive bookkeeping.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"
#include "userland/base/common/archive.h"

ZC_STUB_STATIC static int load_path(struct lk_ctx *ctx, const char *path);
ZC_STUB_STATIC static struct lk_file *add_file(struct lk_ctx *ctx, enum lk_file_kind kind, struct zc_obj *object, const char *name, int owned);
ZC_STUB_STATIC static int open_archive(struct lk_ctx *ctx, const char *path, const unsigned char *bytes, size_t size);
ZC_STUB_STATIC static int index_member(struct lk_ctx *ctx, struct lk_archive *archive, size_t member);
ZC_STUB_STATIC static const char *member_display_name(struct lk_ctx *ctx, const char *archive_path, const char *member_name);
ZC_STUB_STATIC static int is_elf(const unsigned char *bytes, size_t size);
ZC_STUB_STATIC static int is_archive(const unsigned char *bytes, size_t size);

/*
 * Initializes a link: tables, the target's relocation part, the base address (the target's static base for EXEC, else 0), and the synthetic "<common>" file with one NOBITS .bss for COMMON symbols.
 */
int
lk_ctx_init(
	struct lk_ctx *ctx,
	const struct lk_options *options,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(options);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/*
 * Frees a link: the objects it owns (read from files, archive members not loaded included), its tables, arena and image.
 */
void
lk_ctx_free(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/*
 * Reads the inputs in command order: in-memory objects (borrowed), object files, archives (indexed, members loaded later) and shared objects, and adds each object and shared object's symbols to the table.
 */
int
lk_load_inputs(
	struct lk_ctx *ctx,
	const struct lk_input *inputs,
	size_t count)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(inputs);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
	return 0;
}

/*
 * Makes one archive member a file of the link and adds its symbols.
 */
int
lk_load_archive_member(
	struct lk_ctx *ctx,
	struct lk_archive *archive,
	size_t member)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(archive);
	ZC_UNUSED_PARAMETER(member);

	ZC_STUB();
	return 0;
}

/* Reads, classifies, adds. */
ZC_STUB_STATIC static int
load_path(
	struct lk_ctx *ctx,
	const char *path)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(path);

	ZC_STUB();
	return 0;
}

/* Appends with arrays sized from the object. */
ZC_STUB_STATIC static struct lk_file *
add_file(
	struct lk_ctx *ctx,
	enum lk_file_kind kind,
	struct zc_obj *object,
	const char *name,
	int owned)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(kind);
	ZC_UNUSED_PARAMETER(object);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(owned);

	ZC_STUB();
	return NULL;
}

/* Opens an archive from its bytes and indexes the members' defined globals. */
ZC_STUB_STATIC static int
open_archive(
	struct lk_ctx *ctx,
	const char *path,
	const unsigned char *bytes,
	size_t size)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(path);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}

/* Adds the member's defined globals to archive->index. */
ZC_STUB_STATIC static int
index_member(
	struct lk_ctx *ctx,
	struct lk_archive *archive,
	size_t member)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(archive);
	ZC_UNUSED_PARAMETER(member);

	ZC_STUB();
	return 0;
}

/* "lib.a(m.o)" in the arena. */
ZC_STUB_STATIC static const char *
member_display_name(
	struct lk_ctx *ctx,
	const char *archive_path,
	const char *member_name)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(archive_path);
	ZC_UNUSED_PARAMETER(member_name);

	ZC_STUB();
	return NULL;
}

/* Tells whether bytes start with the ELF magic. */
ZC_STUB_STATIC static int
is_elf(
	const unsigned char *bytes,
	size_t size)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}

/* Tells whether bytes start with the archive magic. */
ZC_STUB_STATIC static int
is_archive(
	const unsigned char *bytes,
	size_t size)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}
