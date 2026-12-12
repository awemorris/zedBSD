/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Loads an x86_64 object into executable host memory and runs it, for the
 * comparison of generated code with the IR interpreter on an x86_64 host.
 * Each import gets a stub "jmp *slot(%rip)" next to the code, so that
 * calls reach host functions anywhere in the address space.
 */

#include <stdint.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "tests/x64run.h"

ZC_STUB_STATIC static int x64run_place_sections(const struct zc_obj *obj, struct x64run_image *image, char *message, size_t message_size);
ZC_STUB_STATIC static int x64run_apply(const struct zc_obj *obj, const struct x64run_import *imports, size_t import_count, struct x64run_image *image, char *message, size_t message_size);
ZC_STUB_STATIC static void *x64run_find_import(const struct x64run_import *imports, size_t import_count, const char *name);
ZC_STUB_STATIC static void **x64run_got_slot(struct x64run_image *image, void *address);
ZC_STUB_STATIC static void *x64run_import_stub(struct x64run_image *image, void *address);

/*
 * Loads obj, resolving undefined symbols from imports: 0, or -1 with message filled.
 */
int
x64run_load(
	const struct zc_obj *obj,
	const struct x64run_import *imports,
	size_t import_count,
	struct x64run_image *image,
	char *message,
	size_t message_size)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(imports);
	ZC_UNUSED_PARAMETER(import_count);
	ZC_UNUSED_PARAMETER(image);
	ZC_UNUSED_PARAMETER(message);
	ZC_UNUSED_PARAMETER(message_size);

	ZC_STUB();
	return -1;
}

/*
 * Returns the host address of the defined symbol name, or NULL.
 */
void *
x64run_symbol(
	const struct x64run_image *image,
	const struct zc_obj *obj,
	const char *name)
{
	ZC_UNUSED_PARAMETER(image);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return NULL;
}

/*
 * Unmaps a loaded image.
 */
void
x64run_unload(
	struct x64run_image *image)
{
	ZC_UNUSED_PARAMETER(image);

	ZC_STUB();
}

/* Maps the allocated sections and records their addresses. */
ZC_STUB_STATIC static int
x64run_place_sections(
	const struct zc_obj *obj,
	struct x64run_image *image,
	char *message,
	size_t message_size)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(image);
	ZC_UNUSED_PARAMETER(message);
	ZC_UNUSED_PARAMETER(message_size);

	ZC_STUB();
	return 0;
}

/* Applies every relocation of the loaded sections. */
ZC_STUB_STATIC static int
x64run_apply(
	const struct zc_obj *obj,
	const struct x64run_import *imports,
	size_t import_count,
	struct x64run_image *image,
	char *message,
	size_t message_size)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(imports);
	ZC_UNUSED_PARAMETER(import_count);
	ZC_UNUSED_PARAMETER(image);
	ZC_UNUSED_PARAMETER(message);
	ZC_UNUSED_PARAMETER(message_size);

	ZC_STUB();
	return 0;
}

/* Returns the host address of an import, or NULL. */
ZC_STUB_STATIC static void *
x64run_find_import(
	const struct x64run_import *imports,
	size_t import_count,
	const char *name)
{
	ZC_UNUSED_PARAMETER(imports);
	ZC_UNUSED_PARAMETER(import_count);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return NULL;
}

/* Returns the GOT slot holding address, making it once. */
ZC_STUB_STATIC static void **
x64run_got_slot(
	struct x64run_image *image,
	void *address)
{
	ZC_UNUSED_PARAMETER(image);
	ZC_UNUSED_PARAMETER(address);

	ZC_STUB();
	return NULL;
}

/* Makes the stub and slot of an import and returns the stub's address. */
ZC_STUB_STATIC static void *
x64run_import_stub(
	struct x64run_image *image,
	void *address)
{
	ZC_UNUSED_PARAMETER(image);
	ZC_UNUSED_PARAMETER(address);

	ZC_STUB();
	return NULL;
}
