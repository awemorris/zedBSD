/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ELF64 relocatable writer.
 *
 * The header table keeps the object's section numbering, followed by the
 * .rela sections, .note.GNU-stack when absent, .symtab, .strtab and
 * .shstrtab.  Local symbols come first and relocations are renumbered
 * accordingly.  Names are not shared in the string tables: the output is
 * simple and depends only on the object.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

ZC_STUB_STATIC static void build_symbol_order(const struct zc_obj *obj, uint32_t *renumber, uint32_t *order, uint32_t *first_global);
ZC_STUB_STATIC static uint32_t add_string(struct zc_buf *table, const char *name);
ZC_STUB_STATIC static int check_object(const struct zc_obj *obj, struct zc_diag *diag);

/*
 * Writes the object as an ELF64 relocatable file appended to out.
 */
int
zc_elf_write_rel(
	const struct zc_obj *obj,
	struct zc_buf *out,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}

/* Order[new] = old, renumber[old] = new. */
ZC_STUB_STATIC static void
build_symbol_order(
	const struct zc_obj *obj,
	uint32_t *renumber,
	uint32_t *order,
	uint32_t *first_global)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(renumber);
	ZC_UNUSED_PARAMETER(order);
	ZC_UNUSED_PARAMETER(first_global);

	ZC_STUB();
}

/* Appends name and NUL, returns its offset (0 for "") */
ZC_STUB_STATIC static uint32_t
add_string(
	struct zc_buf *table,
	const char *name)
{
	ZC_UNUSED_PARAMETER(table);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/* Rejects what the writer cannot write: 0 or -1 after a diagnostic. */
ZC_STUB_STATIC static int
check_object(
	const struct zc_obj *obj,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
}
