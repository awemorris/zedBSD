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
 *
 * The image is one mapping: a readable guard page first (so that a
 * sanitizer that looks at the bytes before a function entry stays inside
 * the mapping), then each allocated section on its own pages, then the
 * pages of import stubs, then the pages of slots (the GOT entries, which
 * the stubs also jump through).  Every address in the image is within 2 GiB
 * of every other, so a 32-bit displacement between two of them always fits.
 * The relocations are applied here from the formulas of the psABI (S + A - P
 * and the like), written independently of the linker.
 */

/* MAP_ANONYMOUS is not in the strict standard headers. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "tests/x64run.h"

/* The size of a stub: "jmp *disp32(%rip)" is 6 bytes, padded to 8 with int3. */
#define X64RUN_STUB_SIZE 8U

/* The size of a slot: one host address. */
#define X64RUN_SLOT_SIZE 8U

/* The longest image the loader makes; every displacement inside it fits in 32 bits. */
#define X64RUN_IMAGE_MAX ((size_t)1 << 30)

/*
 * What the loader is working on: where the stubs start, how many fit and
 * which host address each one reaches.  It exists only during one load.
 */
struct x64run_state {
	unsigned char *stub_area;	/* start of the stub pages */
	size_t stub_capacity;		/* stubs that fit */
	size_t stub_count;		/* stubs made */
	void **stub_addresses;		/* the host address each stub reaches */
	size_t got_capacity;		/* slots that fit */
};

/*
 * The state of the load in progress.  One load runs at a time (the tests are
 * single-threaded) and the state is cleared when it ends; a loaded image
 * does not refer to it.
 */
static struct x64run_state x64run_current;

static int x64run_place_sections(const struct zc_obj *obj, struct x64run_image *image, char *message, size_t message_size);
static int x64run_apply(const struct zc_obj *obj, const struct x64run_import *imports, size_t import_count, struct x64run_image *image, char *message, size_t message_size);
static void *x64run_find_import(const struct x64run_import *imports, size_t import_count, const char *name);
static void **x64run_got_slot(struct x64run_image *image, void *address);
static void *x64run_import_stub(struct x64run_image *image, void *address);
static int x64run_protect(const struct zc_obj *obj, const struct x64run_image *image, char *message, size_t message_size);
static int x64run_store32(unsigned char *place, int64_t value, const char *name, char *message, size_t message_size);
static void x64run_fail(char *message, size_t message_size, const char *what, const char *name);
static size_t x64run_page_size(void);
static size_t x64run_round_up(size_t value, size_t unit);
static int x64run_is_allocated(const struct zc_obj_section *section);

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
	int status;

	/* Starts with an empty image so that a failure leaves nothing to free. */
	memset(image, 0, sizeof(*image));
	memset(&x64run_current, 0, sizeof(x64run_current));
	if (message_size > 0)
		message[0] = '\0';

	/* Maps and fills the sections. */
	status = x64run_place_sections(obj, image, message, message_size);
	if (status == 0)
		status = x64run_apply(obj, imports, import_count, image, message, message_size);

	/* Makes the code executable once every relocation is written. */
	if (status == 0)
		status = x64run_protect(obj, image, message, message_size);

	/* The stub table is only needed while loading. */
	free(x64run_current.stub_addresses);
	memset(&x64run_current, 0, sizeof(x64run_current));
	if (status != 0) {
		x64run_unload(image);
		return -1;
	}

	return 0;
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
	const struct zc_obj_symbol *symbol;
	size_t index;

	/* Looks for a symbol of that name that is defined in a section the image holds. */
	for (index = 1;
	     index < obj->symbols.count;
	     index++) {
		symbol = zc_vec_at(&obj->symbols, index);
		if (strcmp(symbol->name, name) != 0)
			continue;

		if (symbol->section == ZC_OBJ_UNDEF || symbol->section >= obj->sections.count)
			continue;

		if (image->section_address[symbol->section] == 0)
			continue;

		return (void *)(uintptr_t)(image->section_address[symbol->section] + symbol->value);
	}

	return NULL;
}

/*
 * Unmaps a loaded image.
 */
void
x64run_unload(
	struct x64run_image *image)
{
	/* Unmaps the whole image and forgets the tables. */
	if (image->base != NULL)
		munmap(image->base, image->size);

	free(image->section_address);
	memset(image, 0, sizeof(*image));
}

/* Maps the allocated sections and records their addresses. */
static int
x64run_place_sections(
	const struct zc_obj *obj,
	struct x64run_image *image,
	char *message,
	size_t message_size)
{
	const struct zc_obj_section *section;
	size_t page;
	size_t total;
	size_t offset;
	size_t index;
	size_t symbol_count;
	size_t reloc_count;
	size_t slot_bytes;
	size_t stub_bytes;
	void *mapping;

	page = x64run_page_size();

	/* One address per section, 0 for a section that is not loaded. */
	image->section_address = zc_xcalloc(obj->sections.count + 1, sizeof(uint64_t));

	/* Counts what the stubs and the slots need at most: one stub per symbol, one slot per relocation or symbol. */
	symbol_count = obj->symbols.count;
	reloc_count = 0;
	for (index = 1;
	     index < obj->sections.count;
	     index++) {
		section = zc_vec_at(&obj->sections, index);
		reloc_count += section->relocs.count;
	}

	/* The guard page first, then each allocated section on its own pages. */
	total = page;
	for (index = 1;
	     index < obj->sections.count;
	     index++) {
		section = zc_vec_at(&obj->sections, index);
		if (!x64run_is_allocated(section))
			continue;

		total += x64run_round_up((size_t)section->size, page);
	}

	/* Then the stub pages and the slot pages; the whole image must stay far below 2 GiB. */
	stub_bytes = x64run_round_up(symbol_count * X64RUN_STUB_SIZE, page);
	slot_bytes = x64run_round_up((reloc_count + symbol_count) * X64RUN_SLOT_SIZE, page);
	total += stub_bytes + slot_bytes;
	if (total >= X64RUN_IMAGE_MAX) {
		x64run_fail(message, message_size, "image too large", "");
		return -1;
	}

	/* One anonymous read-write mapping holds everything; its bytes start as zero, which is what a .bss needs. */
	mapping = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mapping == MAP_FAILED) {
		x64run_fail(message, message_size, "mmap failed", "");
		return -1;
	}

	image->base = mapping;
	image->size = total;

	/* Copies each allocated section to its own pages. */
	offset = page;
	for (index = 1;
	     index < obj->sections.count;
	     index++) {
		section = zc_vec_at(&obj->sections, index);
		if (!x64run_is_allocated(section))
			continue;

		image->section_address[index] = (uint64_t)(uintptr_t)(image->base + offset);
		if (section->type != ZC_SHT_NOBITS && section->data.length > 0)
			memcpy(image->base + offset, section->data.data, section->data.length);

		offset += x64run_round_up((size_t)section->size, page);
	}

	/* The stubs come next, then the slots. */
	x64run_current.stub_area = image->base + offset;
	x64run_current.stub_capacity = symbol_count;
	x64run_current.stub_addresses = zc_xcalloc(symbol_count + 1, sizeof(void *));
	offset += stub_bytes;
	image->got = (void **)(void *)(image->base + offset);
	image->got_count = 0;
	x64run_current.got_capacity = reloc_count + symbol_count;

	return 0;
}

/* Applies every relocation of the loaded sections. */
static int
x64run_apply(
	const struct zc_obj *obj,
	const struct x64run_import *imports,
	size_t import_count,
	struct x64run_image *image,
	char *message,
	size_t message_size)
{
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	size_t section_index;
	size_t reloc_index;
	size_t width;
	unsigned char *place;
	uint64_t place_address;
	uint64_t symbol_address;
	uint64_t target;
	void *host;
	void *stub;
	void **slot;
	int is_import;
	int status;

	for (section_index = 1;
	     section_index < obj->sections.count;
	     section_index++) {
		section = zc_vec_at(&obj->sections, section_index);
		if (!x64run_is_allocated(section))
			continue;

		for (reloc_index = 0;
		     reloc_index < section->relocs.count;
		     reloc_index++) {
			reloc = zc_vec_at(&section->relocs, reloc_index);

			/* The bytes to patch must lie inside the section. */
			width = 4;
			if (reloc->type == ZC_R_X86_64_64)
				width = 8;

			if (reloc->offset + width > section->size) {
				x64run_fail(message, message_size, "relocation outside the section", section->name);
				return -1;
			}

			place = (unsigned char *)(uintptr_t)(image->section_address[section_index] + reloc->offset);
			place_address = (uint64_t)(uintptr_t)place;

			/* The symbol is an import (undefined), an absolute value, or in a loaded section. */
			symbol = zc_vec_at(&obj->symbols, reloc->symbol);
			is_import = 0;
			host = NULL;
			if (symbol->section == ZC_OBJ_UNDEF) {
				host = x64run_find_import(imports, import_count, symbol->name);
				if (host == NULL) {
					x64run_fail(message, message_size, "undefined symbol", symbol->name);
					return -1;
				}

				is_import = 1;
				symbol_address = (uint64_t)(uintptr_t)host;
			} else if (symbol->section == ZC_OBJ_ABS) {
				symbol_address = symbol->value;
			} else if (symbol->section >= obj->sections.count || image->section_address[symbol->section] == 0) {
				x64run_fail(message, message_size, "symbol is in no loaded section", symbol->name);
				return -1;
			} else {
				symbol_address = image->section_address[symbol->section] + symbol->value;
			}

			switch (reloc->type) {
			case ZC_R_X86_64_64:
				/* S + A, eight bytes; an import's host address is written directly. */
				target = symbol_address + (uint64_t)reloc->addend;
				memcpy(place, &target, 8);
				break;

			case ZC_R_X86_64_PC32:
			case ZC_R_X86_64_PLT32:
				/* S + A - P, four signed bytes; an import is reached through its stub. */
				if (is_import) {
					stub = x64run_import_stub(image, host);
					if (stub == NULL) {
						x64run_fail(message, message_size, "no room for the stub of", symbol->name);
						return -1;
					}

					symbol_address = (uint64_t)(uintptr_t)stub;
				}

				status = x64run_store32(place, (int64_t)(symbol_address + (uint64_t)reloc->addend - place_address), symbol->name, message, message_size);
				if (status != 0)
					return -1;

				break;

			case ZC_R_X86_64_32S:
				/* S + A as a sign-extended 32-bit address; a host function's address cannot be one. */
				if (is_import) {
					x64run_fail(message, message_size, "absolute 32-bit reference to the import", symbol->name);
					return -1;
				}

				status = x64run_store32(place, (int64_t)(symbol_address + (uint64_t)reloc->addend), symbol->name, message, message_size);
				if (status != 0)
					return -1;

				break;

			case ZC_R_X86_64_GOTPCREL:
			case ZC_R_X86_64_GOTPCRELX:
			case ZC_R_X86_64_REX_GOTPCRELX:
				/* G + A - P, where G is the slot that holds the symbol's address. */
				slot = x64run_got_slot(image, (void *)(uintptr_t)symbol_address);
				if (slot == NULL) {
					x64run_fail(message, message_size, "no room for the slot of", symbol->name);
					return -1;
				}

				status = x64run_store32(place, (int64_t)((uint64_t)(uintptr_t)slot + (uint64_t)reloc->addend - place_address), symbol->name, message, message_size);
				if (status != 0)
					return -1;

				break;

			default:
				x64run_fail(message, message_size, "unsupported relocation against", symbol->name);
				return -1;
			}
		}
	}

	return 0;
}

/* Returns the host address of an import, or NULL. */
static void *
x64run_find_import(
	const struct x64run_import *imports,
	size_t import_count,
	const char *name)
{
	size_t index;

	/* The first import of that name. */
	for (index = 0;
	     index < import_count;
	     index++) {
		if (strcmp(imports[index].name, name) == 0)
			return imports[index].address;
	}

	return NULL;
}

/* Returns the GOT slot holding address, making it once. */
static void **
x64run_got_slot(
	struct x64run_image *image,
	void *address)
{
	size_t index;

	/* A slot that already holds the address is shared. */
	for (index = 0;
	     index < image->got_count;
	     index++) {
		if (image->got[index] == address)
			return &image->got[index];
	}

	/* Makes the next slot. */
	if (image->got_count >= x64run_current.got_capacity)
		return NULL;

	image->got[image->got_count] = address;
	image->got_count++;
	return &image->got[image->got_count - 1];
}

/* Makes the stub and slot of an import and returns the stub's address. */
static void *
x64run_import_stub(
	struct x64run_image *image,
	void *address)
{
	size_t index;
	unsigned char *stub;
	void **slot;
	int32_t displacement;

	/* A stub made for the address before is reused. */
	for (index = 0;
	     index < x64run_current.stub_count;
	     index++) {
		if (x64run_current.stub_addresses[index] == address)
			return x64run_current.stub_area + index * X64RUN_STUB_SIZE;
	}

	/* Makes the slot that holds the host address, and the next stub. */
	slot = x64run_got_slot(image, address);
	if (slot == NULL)
		return NULL;

	if (x64run_current.stub_count >= x64run_current.stub_capacity)
		return NULL;

	index = x64run_current.stub_count;
	x64run_current.stub_count++;
	x64run_current.stub_addresses[index] = address;
	stub = x64run_current.stub_area + index * X64RUN_STUB_SIZE;

	/* jmp *disp32(%rip): FF 25, the displacement counted from the end of the 6-byte instruction. */
	displacement = (int32_t)((int64_t)((uint64_t)(uintptr_t)slot - ((uint64_t)(uintptr_t)stub + 6)));
	stub[0] = 0xFF;
	stub[1] = 0x25;
	memcpy(stub + 2, &displacement, 4);

	/* The two padding bytes are int3, so that a stray fall-through stops. */
	stub[6] = 0xCC;
	stub[7] = 0xCC;
	return stub;
}

/* Makes the stub pages and every code section executable (and no longer writable). */
static int
x64run_protect(
	const struct zc_obj *obj,
	const struct x64run_image *image,
	char *message,
	size_t message_size)
{
	const struct zc_obj_section *section;
	size_t page;
	size_t index;
	int status;

	page = x64run_page_size();

	/* The stub pages. */
	status = mprotect(x64run_current.stub_area, x64run_round_up(x64run_current.stub_capacity * X64RUN_STUB_SIZE, page), PROT_READ | PROT_EXEC);
	if (status != 0) {
		x64run_fail(message, message_size, "mprotect failed", "stubs");
		return -1;
	}

	/* Each section with code. */
	for (index = 1;
	     index < obj->sections.count;
	     index++) {
		section = zc_vec_at(&obj->sections, index);
		if (!x64run_is_allocated(section))
			continue;

		if ((section->flags & ZC_SHF_EXECINSTR) == 0)
			continue;

		status = mprotect((void *)(uintptr_t)image->section_address[index], x64run_round_up((size_t)section->size, page), PROT_READ | PROT_EXEC);
		if (status != 0) {
			x64run_fail(message, message_size, "mprotect failed", section->name);
			return -1;
		}
	}

	return 0;
}

/* Stores a signed 32-bit value at place when value fits. */
static int
x64run_store32(
	unsigned char *place,
	int64_t value,
	const char *name,
	char *message,
	size_t message_size)
{
	int32_t narrow;

	/* A displacement or address outside 32 bits cannot be written. */
	if (value < INT32_MIN || value > INT32_MAX) {
		x64run_fail(message, message_size, "relocation does not fit in 32 bits", name);
		return -1;
	}

	narrow = (int32_t)value;
	memcpy(place, &narrow, 4);
	return 0;
}

/* Writes a failure message: what failed and the name it concerns. */
static void
x64run_fail(
	char *message,
	size_t message_size,
	const char *what,
	const char *name)
{
	/* A caller that wants no message passes a zero size. */
	if (message_size == 0)
		return;

	snprintf(message, message_size, "%s %s", what, name);
}

/* Returns the host page size. */
static size_t
x64run_page_size(void)
{
	long size;

	/* A page is at least 4 KiB on the hosts that run this. */
	size = sysconf(_SC_PAGESIZE);
	if (size < 4096)
		return 4096;

	return (size_t)size;
}

/* Rounds value up to a multiple of unit; a value of 0 takes one unit, so that an empty section still has a page. */
static size_t
x64run_round_up(
	size_t value,
	size_t unit)
{
	if (value == 0)
		return unit;

	return (value + unit - 1) / unit * unit;
}

/* Tells whether a section is part of the program image. */
static int
x64run_is_allocated(
	const struct zc_obj_section *section)
{
	/* Only sections that occupy memory at run time. */
	if ((section->flags & ZC_SHF_ALLOC) == 0)
		return 0;

	if (section->type != ZC_SHT_PROGBITS && section->type != ZC_SHT_NOBITS)
		return 0;

	return 1;
}

/*
 * Loads obj as x64run_load does and binds its local-exec TLS references
 * into the caller's area: 0, or -1 with message filled.
 */
int
x64run_load_tls(
	const struct zc_obj *obj,
	const struct x64run_import *imports,
	size_t import_count,
	struct x64run_tls *tls,
	struct x64run_image *image,
	char *message,
	size_t message_size)
{
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(imports);
	ZC_UNUSED_PARAMETER(import_count);
	ZC_UNUSED_PARAMETER(tls);
	ZC_UNUSED_PARAMETER(image);
	ZC_UNUSED_PARAMETER(message);
	ZC_UNUSED_PARAMETER(message_size);

	ZC_STUB();
	return -1;
}
