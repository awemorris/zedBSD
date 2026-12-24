/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The output image and file: the copied input bytes, the ELF header, the
 * program headers, the static symbol table (unless stripped), the section
 * headers, written atomically with mode 0755.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

static void number_sections(struct lk_ctx *ctx, struct zc_vec *headers);
static void build_symtab(struct lk_ctx *ctx, struct zc_buf *symtab, struct zc_buf *strtab, uint32_t *first_global);
static int symbol_binds_locally(const struct lk_symbol *symbol);
static uint32_t symbol_section_index(const struct lk_ctx *ctx, const struct lk_symbol *symbol);
static void put_headers(struct lk_ctx *ctx, uint64_t shoff, uint16_t shnum, uint16_t shstrndx);
static void put_section_headers(struct lk_ctx *ctx, const struct zc_vec *headers, uint64_t shoff);
static uint32_t header_index_of_rank(const struct lk_ctx *ctx, enum lk_section_rank rank);
static void add_symbol(const struct lk_ctx *ctx, const struct lk_symbol *symbol, struct zc_buf *symtab, struct zc_buf *strtab);
static int symbol_is_listed(const struct lk_ctx *ctx, const struct lk_symbol *symbol);
static unsigned word_size(const struct lk_ctx *ctx);

/*
 * Allocates the output image to the end of the last segment's file part and copies the input sections' bytes into it.
 */
int
lk_image_prepare(
	struct lk_ctx *ctx)
{
	const struct lk_segment *segment;
	struct lk_output_section *output;
	struct lk_input_section *member;
	const struct zc_obj_section *input;
	uint64_t length;
	size_t index;
	size_t member_index;
	unsigned char *destination;

	/* The image reaches the end of the file part of the farthest load or TLS segment, and at least the start of each (a load without contents must still start inside the file). */
	length = ctx->header_size;
	for (index = 0; index < ctx->segments.count; index++) {
		segment = zc_vec_at(&ctx->segments, index);
		if (segment->type != ZC_PT_LOAD && segment->type != ZC_PT_TLS)
			continue;
		if (segment->offset + segment->file_size > length)
			length = segment->offset + segment->file_size;
	}

	/* Starts the image with zeros: the places no section covers read as zero. */
	zc_buf_reset(&ctx->image);
	zc_buf_zero(&ctx->image, (size_t)length);

	/* Copies the contents of every section that has some. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if ((output->flags & ZC_SHF_ALLOC) == 0)
			continue;
		if (output->type == ZC_SHT_NOBITS)
			continue;
		if (output->size == 0)
			continue;
		if (output->offset + output->size > length)
			zc_internal_error(__FILE__, __LINE__, "an output section reaches past the end of the image");

		/* The gaps that alignment leaves between the members of executable code stop the CPU if it ever runs into them. */
		destination = ctx->image.data + output->offset;
		if ((output->flags & ZC_SHF_EXECINSTR) != 0 && output->synthetic == 0)
			memset(destination, ctx->ops->text_fill, (size_t)output->size);

		/* A section the linker builds is filled in by the stage that makes it; what it has already is copied. */
		if (output->synthetic != 0 && output->contents.length != 0) {
			if (output->contents.length > output->size)
				zc_internal_error(__FILE__, __LINE__, "a built section is larger than its size");
			memcpy(destination, output->contents.data, output->contents.length);
		}

		/* Copies each input section to its place in the output section. */
		for (member_index = 0; member_index < output->members.count; member_index++) {
			member = *(struct lk_input_section **)zc_vec_at(&output->members, member_index);
			input = member->section;

			/* Zero-filled memory that a linker script put among code reads as zeros, not as the fill of the gaps. */
			if (input->type == ZC_SHT_NOBITS && (output->flags & ZC_SHF_EXECINSTR) != 0 && output->synthetic == 0) {
				memset(destination + member->offset, 0, (size_t)lk_section_size(member));
				continue;
			}
			if (input->type == ZC_SHT_NOBITS || input->data.length == 0)
				continue;
			if (input->data.length > output->size - member->offset)
				zc_internal_error(__FILE__, __LINE__, "an input section is larger than its place");
			memcpy(destination + member->offset, input->data.data, input->data.length);
		}
	}

	/* Succeeded: the image holds the sections' contents, unrelocated. */
	return 0;
}

/*
 * Returns the image byte of an address inside an allocated, non-NOBITS output section; anything else is an internal error.
 */
unsigned char *
lk_image_at(
	struct lk_ctx *ctx,
	uint64_t address)
{
	struct lk_output_section *output;
	size_t index;

	/* Finds the section that holds the address. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if ((output->flags & ZC_SHF_ALLOC) == 0)
			continue;
		if (output->type == ZC_SHT_NOBITS)
			continue;
		if (output->size == 0)
			continue;
		if (address < output->address || address - output->address >= output->size)
			continue;

		/* Succeeded: the image byte of the address. */
		return ctx->image.data + output->offset + (address - output->address);
	}

	/* No section with contents holds the address: the caller's own mistake. */
	zc_internal_error(__FILE__, __LINE__, "an address outside every output section's contents was asked for");
	return NULL;
}

/*
 * Adds the ELF header, program headers, .symtab, .strtab, .shstrtab and section headers to the image and writes the output file.
 */
int
lk_write_output(
	struct lk_ctx *ctx)
{
	struct zc_vec headers;
	struct zc_buf symtab;
	struct zc_buf strtab;
	struct zc_buf shstrtab;
	struct zc_elf_shdr *header;
	struct lk_output_section *output;
	struct zc_elf_form form;
	uint32_t first_global;
	uint64_t shoff;
	size_t index;
	size_t symtab_index;
	size_t strtab_index;
	size_t shstrtab_index;
	int error;
	int stripped;

	/* The file's form (class and byte order) comes from the target. */
	zc_elf_form_of(ctx->target, &form);

	/* One header for each section the output file has, the null header first. */
	zc_vec_init(&headers, sizeof(struct zc_elf_shdr));
	zc_buf_init(&symtab);
	zc_buf_init(&strtab);
	zc_buf_init(&shstrtab);
	number_sections(ctx, &headers);
	if (headers.count >= ZC_SHN_LORESERVE) {
		zc_error(ctx->diag, NULL, "the output has too many sections");
		zc_vec_free(&headers);
		return -1;
	}

	/* The three sections the linker adds are the last headers; a stripped output has no symbol table. */
	stripped = ctx->options->strip;
	shstrtab_index = headers.count - 1;
	strtab_index = 0;
	symtab_index = 0;
	if (stripped == 0) {
		strtab_index = headers.count - 2;
		symtab_index = headers.count - 3;
	}

	/* The section names: a table that starts with the empty name. */
	zc_buf_putc(&shstrtab, 0);
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->header_index == 0)
			continue;
		header = zc_vec_at(&headers, output->header_index);
		header->name = (uint32_t)shstrtab.length;
		zc_buf_puts(&shstrtab, output->name);
		zc_buf_putc(&shstrtab, 0);
	}
	if (stripped == 0) {
		header = zc_vec_at(&headers, symtab_index);
		header->name = (uint32_t)shstrtab.length;
		zc_buf_puts(&shstrtab, ".symtab");
		zc_buf_putc(&shstrtab, 0);
		header = zc_vec_at(&headers, strtab_index);
		header->name = (uint32_t)shstrtab.length;
		zc_buf_puts(&shstrtab, ".strtab");
		zc_buf_putc(&shstrtab, 0);
	}
	header = zc_vec_at(&headers, shstrtab_index);
	header->name = (uint32_t)shstrtab.length;
	zc_buf_puts(&shstrtab, ".shstrtab");
	zc_buf_putc(&shstrtab, 0);

	/* The symbol table and its strings, appended to the image after the loaded part. */
	first_global = 1;
	if (stripped == 0) {
		build_symtab(ctx, &symtab, &strtab, &first_global);
		zc_buf_align(&ctx->image, word_size(ctx), 0);
		header = zc_vec_at(&headers, symtab_index);
		header->offset = ctx->image.length;
		header->size = symtab.length;
		header->info = first_global;
		zc_buf_append(&ctx->image, symtab.data, symtab.length);
		header = zc_vec_at(&headers, strtab_index);
		header->offset = ctx->image.length;
		header->size = strtab.length;
		zc_buf_append(&ctx->image, strtab.data, strtab.length);
	}

	/* The section name table. */
	header = zc_vec_at(&headers, shstrtab_index);
	header->offset = ctx->image.length;
	header->size = shstrtab.length;
	zc_buf_append(&ctx->image, shstrtab.data, shstrtab.length);

	/* The section header table closes the file, on a word boundary. */
	zc_buf_align(&ctx->image, word_size(ctx), 0);
	shoff = ctx->image.length;
	zc_buf_zero(&ctx->image, headers.count * zc_elf_shdr_size(&form));
	put_section_headers(ctx, &headers, shoff);

	/* The ELF header and the program headers at the start of the image. */
	put_headers(ctx, shoff, (uint16_t)headers.count, (uint16_t)shstrtab_index);

	/* Writes the file; the writer makes it all or nothing. */
	error = zc_file_write(ctx->options->output, ctx->image.data, ctx->image.length, 0755);
	zc_vec_free(&headers);
	zc_buf_free(&symtab);
	zc_buf_free(&strtab);
	zc_buf_free(&shstrtab);
	if (error != 0) {
		zc_error(ctx->diag, NULL, "cannot write %s: %s", ctx->options->output, strerror(error));
		return -1;
	}

	/* Succeeded: the output file is written. */
	return 0;
}

/* Numbers the sections of the output file: the null section, the output sections that hold something, then the three tables the linker adds; the headers get everything but their names and the three tables' places. */
static void
number_sections(
	struct lk_ctx *ctx,
	struct zc_vec *headers)
{
	struct lk_output_section *output;
	struct zc_elf_shdr *header;
	struct zc_elf_form form;
	size_t index;
	size_t count;
	uint32_t dynsym_index;
	uint32_t dynstr_index;
	uint32_t got_index;

	/* The null section is header 0. */
	zc_elf_form_of(ctx->target, &form);
	zc_vec_push(headers);
	count = 1;

	/* A section with contents (or one the linker builds) gets the next number, in layout order. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		output->header_index = 0;
		if (output->size == 0 && output->synthetic == 0)
			continue;
		output->header_index = (uint32_t)count;
		count++;
		header = zc_vec_push(headers);
		header->type = output->type;
		header->flags = output->flags;
		header->addr = output->address;
		header->offset = output->offset;

		/* A section with no bytes in the file may have its conceptual place past the end of the file (the writable data starts on a new page after the protected part); the header keeps it at the end of the loaded part so the offset stays inside the file. */
		if (output->type == ZC_SHT_NOBITS || output->size == 0) {
			if (output->offset > ctx->image.length)
				header->offset = ctx->image.length;
		}
		header->size = output->size;
		header->addralign = output->align;
		header->entsize = output->entry_size;
	}

	/* The symbol table, its strings and the section names. */
	if (ctx->options->strip == 0) {
		header = zc_vec_push(headers);
		header->type = ZC_SHT_SYMTAB;
		header->link = (uint32_t)(count + 1);
		header->addralign = word_size(ctx);
		header->entsize = zc_elf_sym_size(&form);
		header = zc_vec_push(headers);
		header->type = ZC_SHT_STRTAB;
		header->addralign = 1;
	}
	header = zc_vec_push(headers);
	header->type = ZC_SHT_STRTAB;
	header->addralign = 1;

	/* The links between the dynamic sections: which table names the symbols, which section a relocation section applies to. */
	dynsym_index = header_index_of_rank(ctx, LK_RANK_DYNSYM);
	dynstr_index = header_index_of_rank(ctx, LK_RANK_DYNSTR);
	got_index = header_index_of_rank(ctx, LK_RANK_GOT);
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->header_index == 0)
			continue;
		output->link = 0;
		output->info = 0;
		header = zc_vec_at(headers, output->header_index);

		/* The dynamic symbol table's strings, and the index of the first non-local symbol (only the null symbol is local). */
		if (output->rank == LK_RANK_DYNSYM) {
			output->link = dynstr_index;
			output->info = 1;
		} else if (output->rank == LK_RANK_HASH || output->rank == LK_RANK_VERSYM || output->rank == LK_RANK_RELA_DYN) {
			output->link = dynsym_index;
		} else if (output->rank == LK_RANK_VERDEF) {
			/* The number of the versions, which the section's size does not say. */
			output->link = dynstr_index;
			output->info = lk_version_count(ctx);
		} else if (output->rank == LK_RANK_RELA_PLT) {
			output->link = dynsym_index;
			output->info = got_index;
			header->flags |= ZC_SHF_INFO_LINK;
		} else if (output->rank == LK_RANK_DYNAMIC) {
			output->link = dynstr_index;
		}
		header->link = output->link;
		header->info = output->info;
	}
}

/* Builds the static symbol table and its strings, locals first. */
static void
build_symtab(
	struct lk_ctx *ctx,
	struct zc_buf *symtab,
	struct zc_buf *strtab,
	uint32_t *first_global)
{
	const struct lk_file *file;
	const struct lk_symbol *symbol;
	struct zc_elf_form form;
	size_t file_index;
	size_t index;
	uint32_t symbol_index;
	uint32_t count;

	/* The null symbol and the empty name come first. */
	zc_elf_form_of(ctx->target, &form);
	zc_buf_zero(symtab, zc_elf_sym_size(&form));
	zc_buf_putc(strtab, 0);
	count = 1;

	/* The local symbols of every object, in link order. */
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;
		for (symbol_index = 1; symbol_index < file->object->symbols.count; symbol_index++) {
			symbol = file->symbols[symbol_index];
			if (symbol == NULL || symbol->is_local == 0)
				continue;
			if (symbol_is_listed(ctx, symbol) == 0)
				continue;
			add_symbol(ctx, symbol, symtab, strtab);
			count++;
		}
	}

	/* The names the version script made local and the hidden ones follow the locals of the inputs: all locals come before the first global. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol_binds_locally(symbol) == 0)
			continue;
		if (symbol_is_listed(ctx, symbol) == 0)
			continue;
		add_symbol(ctx, symbol, symtab, strtab);
		count++;
	}

	/* The first global symbol comes after the locals. */
	*first_global = count;

	/* The global symbols, in the order they were first seen. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol_binds_locally(symbol) != 0)
			continue;
		if (symbol_is_listed(ctx, symbol) == 0)
			continue;
		add_symbol(ctx, symbol, symtab, strtab);
	}
}

/* Returns the output section header index of a symbol: its section's, absolute, or undefined. */
static uint32_t
symbol_section_index(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	const struct lk_output_section *output;

	ZC_UNUSED_PARAMETER(ctx);

	/* An undefined weak reference has no section. */
	if (symbol->state == LK_SYM_UNDEFINED)
		return ZC_SHN_UNDEF;

	/* A symbol the linker defines is relative to an output section, or absolute. */
	output = NULL;
	if (symbol->state == LK_SYM_SYNTHETIC) {
		output = symbol->synthetic_section;
	} else if (symbol->state == LK_SYM_DEFINED && symbol->section != NULL) {
		output = symbol->section->output;
	}

	/* A section that is not in the file (an empty one) cannot be named, so the symbol is absolute. */
	if (output == NULL || output->header_index == 0)
		return ZC_SHN_ABS;

	/* Succeeded: the section's header index. */
	return output->header_index;
}

/* Writes the ELF header and the program headers. */
static void
put_headers(
	struct lk_ctx *ctx,
	uint64_t shoff,
	uint16_t shnum,
	uint16_t shstrndx)
{
	struct zc_elf_ehdr ehdr;
	struct zc_elf_phdr phdr;
	struct zc_elf_form form;
	const struct lk_segment *segment;
	const struct lk_file *file;
	size_t index;

	/* The identification: the target's class and byte order, the current version. */
	zc_elf_form_of(ctx->target, &form);
	memset(&ehdr, 0, sizeof(ehdr));
	ehdr.ident[0] = ZC_ELFMAG0;
	ehdr.ident[1] = ZC_ELFMAG1;
	ehdr.ident[2] = ZC_ELFMAG2;
	ehdr.ident[3] = ZC_ELFMAG3;
	ehdr.ident[ZC_EI_CLASS] = (unsigned char)form.elf_class;
	ehdr.ident[ZC_EI_DATA] = ZC_ELFDATA2LSB;
	if (form.big_endian != 0)
		ehdr.ident[ZC_EI_DATA] = ZC_ELFDATA2MSB;
	ehdr.ident[ZC_EI_VERSION] = ZC_EV_CURRENT;

	/* The kind of file, the CPU, and where everything is. */
	ehdr.type = ZC_ET_EXEC;
	if (ctx->options->kind != LK_OUTPUT_EXEC)
		ehdr.type = ZC_ET_DYN;
	ehdr.machine = ctx->target->elf_machine;
	ehdr.version = ZC_EV_CURRENT;
	ehdr.entry = ctx->entry;
	ehdr.phoff = zc_elf_ehdr_size(&form);
	ehdr.shoff = shoff;
	ehdr.flags = ctx->elf_flags;
	ehdr.ehsize = (uint16_t)zc_elf_ehdr_size(&form);
	ehdr.phentsize = (uint16_t)zc_elf_phdr_size(&form);
	ehdr.phnum = (uint16_t)ctx->segments.count;
	ehdr.shentsize = (uint16_t)zc_elf_shdr_size(&form);
	ehdr.shnum = shnum;
	ehdr.shstrndx = shstrndx;

	/* A RISC-V program that uses compressed instructions says so when any of its objects does. */
	if (ctx->target->arch == ZC_ARCH_RISCV64) {
		for (index = 1; index < ctx->files.count; index++) {
			file = *(struct lk_file **)zc_vec_at(&ctx->files, index);
			if (file->kind != LK_FILE_OBJECT)
				continue;
			ehdr.flags |= file->object->elf_flags & ZC_EF_RISCV_RVC;
		}
	}
	zc_elf_put_ehdr_form(&form, ctx->image.data, &ehdr);

	/* The program headers follow the ELF header. */
	for (index = 0; index < ctx->segments.count; index++) {
		segment = zc_vec_at(&ctx->segments, index);
		phdr.type = segment->type;
		phdr.flags = segment->flags;
		phdr.offset = segment->offset;
		phdr.vaddr = segment->vaddr;
		phdr.paddr = segment->paddr;
		phdr.filesz = segment->file_size;
		phdr.memsz = segment->memory_size;
		phdr.align = segment->align;
		zc_elf_put_phdr_form(&form, ctx->image.data + zc_elf_ehdr_size(&form) + index * zc_elf_phdr_size(&form), &phdr);
	}
}

/* Writes the section header table. */
static void
put_section_headers(
	struct lk_ctx *ctx,
	const struct zc_vec *headers,
	uint64_t shoff)
{
	const struct zc_elf_shdr *header;
	struct zc_elf_form form;
	size_t index;

	/* Each header at its place in the table. */
	zc_elf_form_of(ctx->target, &form);
	for (index = 0; index < headers->count; index++) {
		header = zc_vec_at(headers, index);
		zc_elf_put_shdr_form(&form, ctx->image.data + shoff + index * zc_elf_shdr_size(&form), header);
	}
}

/* Returns the header index of the first output section of a rank, or 0. */
static uint32_t
header_index_of_rank(
	const struct lk_ctx *ctx,
	enum lk_section_rank rank)
{
	const struct lk_output_section *output;
	size_t index;

	/* The first one that has a header. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->rank == rank && output->header_index != 0)
			return output->header_index;
	}

	/* None. */
	return 0;
}

/* Tells whether a symbol is written to the static symbol table: 1 or 0. */
static int
symbol_is_listed(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);

	/* The names of sections and of files, and the assembler's local labels, are of no use to a debugger. */
	if (symbol->is_local != 0) {
		if (symbol->type == ZC_STT_SECTION || symbol->type == ZC_STT_FILE)
			return 0;
		if (symbol->name[0] == '\0')
			return 0;
		if (symbol->name[0] == '.' && symbol->name[1] == 'L')
			return 0;
	}

	/* An undefined weak reference is listed; other undefined names are not. */
	if (symbol->state == LK_SYM_UNDEFINED) {
		if (symbol->binding == ZC_STB_WEAK && symbol->is_local == 0)
			return 1;
		return 0;
	}

	/* A symbol in a section the link discarded has nowhere to be. */
	if (symbol->state == LK_SYM_DEFINED && symbol->section != NULL && symbol->section->output == NULL)
		return 0;

	/* Defined symbols are listed; shared and unallocated common symbols are not. */
	if (symbol->state == LK_SYM_DEFINED || symbol->state == LK_SYM_SYNTHETIC)
		return 1;
	return 0;
}

/*
 * Tells whether a global symbol is written as a local one of the static symbol table: 1 or 0.  It is when the version
 * script made it local, and when it is defined with hidden or internal visibility, which binds it inside the output.
 *
 * Procedure referenced: [GABI] "Symbol Visibility" (a hidden or internal symbol of a relocatable object is removed or
 * converted to STB_LOCAL binding when the object is included in an executable file or a shared object).
 */
static int
symbol_binds_locally(
	const struct lk_symbol *symbol)
{
	/* The version script made it local. */
	if (symbol->version_local != 0)
		return 1;

	/* An undefined name keeps its binding, whatever its visibility. */
	if (symbol->state == LK_SYM_UNDEFINED || symbol->state == LK_SYM_SHARED)
		return 0;

	/* A hidden or internal definition is bound inside the output. */
	if (symbol->visibility == ZC_STV_HIDDEN || symbol->visibility == ZC_STV_INTERNAL)
		return 1;

	/* It stays global. */
	return 0;
}

/* Appends one symbol and its name. */
static void
add_symbol(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol,
	struct zc_buf *symtab,
	struct zc_buf *strtab)
{
	struct zc_elf_sym entry;
	struct zc_elf_form form;
	unsigned binding;

	/* The name goes into the string table. */
	entry.name = (uint32_t)strtab->length;
	zc_buf_puts(strtab, symbol->name);
	zc_buf_putc(strtab, 0);

	/* Binding and type, visibility, and section. */
	binding = symbol->binding;
	if (symbol_binds_locally(symbol) != 0)
		binding = ZC_STB_LOCAL;
	entry.info = (unsigned char)((binding << 4) | (symbol->type & 0xfU));
	entry.other = symbol->visibility;
	entry.shndx = (uint16_t)symbol_section_index(ctx, symbol);

	/* The value: an address, except that a thread-local symbol's value is its offset in the template. */
	entry.value = symbol->address;
	if (symbol->type == ZC_STT_TLS && symbol->state != LK_SYM_UNDEFINED)
		entry.value = symbol->address - ctx->tls_address;
	if (symbol->state == LK_SYM_UNDEFINED)
		entry.value = 0;
	entry.size = symbol->size;

	/* Appends the entry. */
	zc_elf_form_of(ctx->target, &form);
	zc_buf_zero(symtab, zc_elf_sym_size(&form));
	zc_elf_put_sym_form(&form, symtab->data + symtab->length - zc_elf_sym_size(&form), &entry);
}

/* Returns the size of a word of the output's ELF class: 4 or 8. */
static unsigned
word_size(
	const struct lk_ctx *ctx)
{
	/* ELF32 tables are aligned on 4 bytes, ELF64 tables on 8. */
	if (ctx->target->elf_class == ZC_ELFCLASS32)
		return 4;

	/* ELF64. */
	return 8;
}
