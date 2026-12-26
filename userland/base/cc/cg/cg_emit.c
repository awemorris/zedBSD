/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The assembly text every target shares: section choice, symbol names and
 * labels, linkage directives, and object data as bytes, zero runs and
 * pointer words with relocations.
 *
 * The output depends only on the module: symbols are written in their
 * numbering order and bytes as they are.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

/*
 * The kinds of section a symbol can be placed in; each fixes the flags and
 * whether the section holds bytes in the file.
 */
#define SECTION_CODE	0U	/* "ax", bytes */
#define SECTION_DATA	1U	/* "aw", bytes */
#define SECTION_RODATA	2U	/* "a", bytes */
#define SECTION_BSS	3U	/* "aw", no bytes */
#define SECTION_TDATA	4U	/* "awT", bytes */
#define SECTION_TBSS	5U	/* "awT", no bytes */

/*
 * The length of a run of zero bytes from which on an object's bytes are
 * written as one .zero line instead of .byte lines.
 */
#define ZERO_RUN_MINIMUM	16U

/*
 * How many bytes one .byte line holds at most.
 */
#define BYTES_PER_LINE		16U

static const char *data_section(const struct ir_module *module, const struct ir_symbol *symbol, struct zc_buf *own);
static const char *standard_data_section(const struct ir_module *module, const struct ir_symbol *symbol);
static unsigned data_kind(const struct ir_module *module, const struct ir_symbol *symbol);
static void emit_section_switch(const struct ir_module *module, const char *section, unsigned kind, int retain, struct zc_buf *out);
static void emit_linkage(const struct ir_module *module, const struct ir_symbol *symbol, const char *name, struct zc_buf *out);
static void emit_visibility(const struct ir_symbol *symbol, const char *name, struct zc_buf *out);
static void emit_bytes(const unsigned char *bytes, uint64_t length, struct zc_buf *out);
static void emit_reloc_word(const struct ir_module *module, const struct ir_data_reloc *reloc, struct zc_buf *out);
static unsigned pointer_size(const struct ir_module *module);
static unsigned log2_align(unsigned align);
static const char *type_marker(const struct ir_module *module);
static unsigned function_alignment(const struct ir_module *module, const struct ir_symbol *symbol);
static uint64_t zero_run_length(const unsigned char *bytes, uint64_t length);
static void emit_object_body(const struct ir_symbol *symbol, const struct ir_module *module, struct zc_buf *out);

/*
 * Symbol = index + 1.
 */
void
cg_emit_symbol_name(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	const struct ir_symbol *entry;

	/* Zero means no symbol. */
	if (symbol == 0)
		zc_internal_error(__FILE__, __LINE__, "name of no symbol");

	/* Writes the name of the symbol that the number plus one stands for. */
	entry = ir_symbol_at(module, symbol - 1);
	zc_buf_puts(out, entry->name);
}

/*
 * ".L<index>.<block>".
 *
 * index is the symbol number of the function, as ir_symbol_find returns it.
 * The label is a name only, with no colon.
 */
void
cg_emit_block_label(
	const struct ir_module *module,
	uint32_t func_symbol,
	uint32_t block,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);

	/* Writes the label name of the block. */
	zc_buf_printf(out, ".L%lu.%lu", (unsigned long)func_symbol, (unsigned long)block);
}

/*
 * ".L<index>.<kind><number>", e.g. ".L12.j0".
 *
 * A kind letter keeps the label apart from the block labels, which have none.
 */
void
cg_emit_local_label(
	const struct ir_module *module,
	uint32_t func_symbol,
	char kind,
	uint32_t number,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);

	/* Writes the label name of the function-local label. */
	zc_buf_printf(out, ".L%lu.%c%lu", (unsigned long)func_symbol, kind, (unsigned long)number);
}

/*
 * Writes the section, alignment, linkage, type and label lines that open a function.
 *
 * symbol is the symbol number of the function, as ir_symbol_find returns it.
 */
void
cg_emit_function_begin(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	const struct ir_symbol *entry;
	const char *section;
	const char *marker;
	struct zc_buf own;
	unsigned power;

	/* Chooses the section: the one the function names, or the code section, or one of the function's own name. */
	zc_buf_init(&own);
	entry = ir_symbol_at(module, symbol);
	section = entry->section;
	if (section == NULL) {
		section = ".text";
		if (module->function_sections || entry->retain) {
			zc_buf_printf(&own, ".text.%s", entry->name);
			section = (const char *)own.data;
		}
	}

	/* Switches to the section and says how the symbol is linked. */
	emit_section_switch(module, section, SECTION_CODE, entry->retain, out);
	zc_buf_free(&own);
	emit_linkage(module, entry, entry->name, out);

	/* Marks the symbol as a function. */
	marker = type_marker(module);
	zc_buf_printf(out, "\t.type %s, %sfunction\n", entry->name, marker);

	/* Aligns the entry. */
	power = function_alignment(module, entry);
	if (power != 0)
		zc_buf_printf(out, "\t.p2align %u\n", power);

	/* Puts the label of the function. */
	zc_buf_printf(out, "%s:\n", entry->name);
}

/*
 * Writes the .size line that closes a function.
 */
void
cg_emit_function_end(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	const struct ir_symbol *entry;

	/* Records the size of the function as the distance from its label to here. */
	entry = ir_symbol_at(module, symbol);
	zc_buf_printf(out, "\t.size %s, .-%s\n", entry->name, entry->name);
}

/*
 * Writes a defined object: section, linkage, alignment, label, bytes, zero runs and pointer words.
 *
 * symbol is the symbol number of the object, as ir_symbol_find returns it.
 */
void
cg_emit_data(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	const struct ir_symbol *entry;
	const char *section;
	const char *marker;
	const char *type_name;
	struct zc_buf own;
	unsigned kind;
	unsigned align;

	/* Chooses the section the object goes to and switches to it. */
	zc_buf_init(&own);
	entry = ir_symbol_at(module, symbol);
	section = data_section(module, entry, &own);
	kind = data_kind(module, entry);
	emit_section_switch(module, section, kind, entry->retain, out);
	zc_buf_free(&own);
	emit_linkage(module, entry, entry->name, out);

	/* Marks the symbol as an object, or as a thread-local one. */
	marker = type_marker(module);
	type_name = "object";
	if (entry->thread_local)
		type_name = "tls_object";

	zc_buf_printf(out, "\t.type %s, %s%s\n", entry->name, marker, type_name);

	/* Aligns the object and puts its label. */
	align = log2_align(entry->align);
	zc_buf_printf(out, "\t.p2align %u\n", align);
	zc_buf_printf(out, "%s:\n", entry->name);

	/* Writes the contents: zeros for a zero-filled object, bytes and pointer words otherwise. */
	emit_object_body(entry, module, out);

	/* Records the size of the object. */
	zc_buf_printf(out, "\t.size %s, %lu\n", entry->name, (unsigned long)entry->size);
}

/*
 * Writes the .weak line and the visibility line of an undefined symbol, each
 * when it applies.
 */
void
cg_emit_reference(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	const struct ir_symbol *entry;

	/* Says that the undefined symbol may stay unresolved. */
	entry = ir_symbol_at(module, symbol);
	if (entry->weak)
		zc_buf_printf(out, "\t.weak %s\n", entry->name);

	/* Says in which module its definition has to be, which the linker holds the reference to. */
	if (entry->linkage != IR_LINK_INTERNAL)
		emit_visibility(entry, entry->name, out);
}

/*
 * Writes an alias: its linkage, visibility and type, and the line that
 * gives it the value of its target.
 */
void
cg_emit_alias(
	const struct ir_module *module,
	uint32_t symbol,
	struct zc_buf *out)
{
	const struct ir_symbol *entry;
	const char *type_name;

	entry = ir_symbol_at(module, symbol);
	emit_linkage(module, entry, entry->name, out);

	/* The type is the target's kind, which the assembler does not copy. */
	type_name = "object";
	if (entry->kind == IR_SYM_FUNCTION)
		type_name = "function";

	zc_buf_printf(out, "\t.type %s, %s%s\n", entry->name, type_marker(module), type_name);
	zc_buf_printf(out, "\t.set %s, %s\n", entry->name, entry->alias);
}

/* Returns the kind of section an object goes to by its flags and data. */
static unsigned
data_kind(
	const struct ir_module *module,
	const struct ir_symbol *symbol)
{
	int is_empty;
	int has_relocs;

	/* An object with no image bytes is zero-filled. */
	is_empty = 1;
	has_relocs = 0;
	if (symbol->data != NULL) {
		if (symbol->data->bytes.length != 0)
			is_empty = 0;

		if (symbol->data->relocs.count != 0)
			has_relocs = 1;
	}

	/* A thread-local object goes to a thread-local section; one with a named section keeps its bytes there. */
	if (symbol->thread_local) {
		if (symbol->section == NULL && is_empty)
			return SECTION_TBSS;

		return SECTION_TDATA;
	}

	/* A named section is filled with bytes even when the object is zero-filled, so no section of its own kind is invented. */
	if (symbol->section != NULL) {
		if (symbol->read_only && !has_relocs)
			return SECTION_RODATA;

		return SECTION_DATA;
	}

	/* A zero-filled object takes no room in the file. */
	if (is_empty)
		return SECTION_BSS;

	/* Constants without pointers are read only. */
	if (symbol->read_only && !has_relocs)
		return SECTION_RODATA;

	/* Constants with pointers are read only too when the position is fixed; otherwise the dynamic linker writes them first. */
	if (symbol->read_only && module->fixed_address)
		return SECTION_RODATA;

	/* Succeeded: ordinary writable data. */
	return SECTION_DATA;
}

/* Returns the section an object goes to: the one it names, the standard one, or with -fdata-sections one of its own, whose name is built in own. */
static const char *
data_section(
	const struct ir_module *module,
	const struct ir_symbol *symbol,
	struct zc_buf *own)
{
	const char *standard;

	/* A section named by the program wins, and no name is added to it. */
	if (symbol->section != NULL)
		return symbol->section;

	/* Without -fdata-sections or retain the object goes to the standard section; a string literal always stays in the shared one. */
	standard = standard_data_section(module, symbol);
	if (!module->data_sections && !symbol->retain)
		return standard;
	if (symbol->string_literal)
		return standard;

	/* The object gets a section of its own, named after it. */
	zc_buf_printf(own, "%s.%s", standard, symbol->name);

	/* Succeeded: the name is in own. */
	return (const char *)own->data;
}

/* Returns the standard section of an object that names none, by its flags and data. */
static const char *
standard_data_section(
	const struct ir_module *module,
	const struct ir_symbol *symbol)
{
	unsigned kind;
	int has_relocs;

	/* The kind of section tells the standard name of it. */
	kind = data_kind(module, symbol);
	if (kind == SECTION_TBSS)
		return ".tbss";

	if (kind == SECTION_TDATA)
		return ".tdata";

	if (kind == SECTION_BSS)
		return ".bss";

	if (kind == SECTION_RODATA) {
		if (symbol->string_literal)
			return ".rodata.str";

		return ".rodata";
	}

	/* Writable data that holds pointers and is const goes where the dynamic linker can make it read only afterwards. */
	has_relocs = 0;
	if (symbol->data != NULL && symbol->data->relocs.count != 0)
		has_relocs = 1;

	if (symbol->read_only && has_relocs)
		return ".data.rel.ro";

	/* Succeeded: the ordinary data section. */
	return ".data";
}

/* Writes the directive that switches to a section; it is written for every symbol so that the text of one symbol does not depend on the one before. */
static void
emit_section_switch(
	const struct ir_module *module,
	const char *section,
	unsigned kind,
	int retain,
	struct zc_buf *out)
{
	const char *flags;
	const char *type_name;
	const char *marker;
	const char *retain_flag;
	int is_code_default;
	int is_data_default;
	int is_bss_default;

	/* The three common sections have a short directive when not retained. */
	is_code_default = (retain == 0 && kind == SECTION_CODE && strcmp(section, ".text") == 0);
	is_data_default = (retain == 0 && kind == SECTION_DATA && strcmp(section, ".data") == 0);
	is_bss_default = (retain == 0 && kind == SECTION_BSS && strcmp(section, ".bss") == 0);

	if (is_code_default) {
		zc_buf_puts(out, "\t.text\n");
		return;
	}

	if (is_data_default) {
		zc_buf_puts(out, "\t.data\n");
		return;
	}

	if (is_bss_default) {
		zc_buf_puts(out, "\t.bss\n");
		return;
	}

	/* Every other section is named with its flags and type. */
	flags = "aw";
	type_name = "progbits";
	if (kind == SECTION_CODE)
		flags = "ax";

	if (kind == SECTION_RODATA)
		flags = "a";

	if (kind == SECTION_BSS)
		type_name = "nobits";

	if (kind == SECTION_TDATA)
		flags = "awT";

	if (kind == SECTION_TBSS) {
		flags = "awT";
		type_name = "nobits";
	}

	/* The lists of start-up and termination functions, with or without a priority in the name, have types of their own, which the linker gathers them by. */
	if (kind == SECTION_DATA && (strcmp(section, ".init_array") == 0 || strncmp(section, ".init_array.", 12) == 0))
		type_name = "init_array";

	if (kind == SECTION_DATA && (strcmp(section, ".fini_array") == 0 || strncmp(section, ".fini_array.", 12) == 0))
		type_name = "fini_array";

	retain_flag = "";
	if (retain != 0)
		retain_flag = "R";

	marker = type_marker(module);
	zc_buf_printf(out, "\t.section %s,\"%s%s\",%s%s\n", section, flags, retain_flag, marker, type_name);
}

/* Writes the linkage and visibility directives of a symbol. */
static void
emit_linkage(
	const struct ir_module *module,
	const struct ir_symbol *symbol,
	const char *name,
	struct zc_buf *out)
{
	ZC_UNUSED_PARAMETER(module);

	/* A symbol of internal linkage stays local to the object file: the assembler's default. */
	if (symbol->linkage == IR_LINK_INTERNAL)
		return;

	/* A weak definition may be replaced by a strong one; any other is global. */
	if (symbol->weak)
		zc_buf_printf(out, "\t.weak %s\n", name);
	else
		zc_buf_printf(out, "\t.globl %s\n", name);

	/* Visibility narrows who may bind to the symbol in a shared object. */
	emit_visibility(symbol, name, out);
}

/* Writes the line of a symbol's visibility, which the default visibility does without. */
static void
emit_visibility(
	const struct ir_symbol *symbol,
	const char *name,
	struct zc_buf *out)
{
	/* At most one of these holds. */
	if (symbol->visibility == ZC_STV_HIDDEN)
		zc_buf_printf(out, "\t.hidden %s\n", name);

	if (symbol->visibility == ZC_STV_PROTECTED)
		zc_buf_printf(out, "\t.protected %s\n", name);

	if (symbol->visibility == ZC_STV_INTERNAL)
		zc_buf_printf(out, "\t.internal %s\n", name);
}

/* Returns the length of the run of zero bytes at the start of bytes. */
static uint64_t
zero_run_length(
	const unsigned char *bytes,
	uint64_t length)
{
	uint64_t count;

	/* Counts zero bytes up to the first other byte. */
	count = 0;
	while (count < length && bytes[count] == 0)
		count++;

	/* Succeeded: the length of the run. */
	return count;
}

/* Writes .byte lines and .zero runs. */
static void
emit_bytes(
	const unsigned char *bytes,
	uint64_t length,
	struct zc_buf *out)
{
	uint64_t position;
	uint64_t run;
	unsigned line_count;
	int stop;

	/* Writes the bytes in order, long zero runs as one line and the rest sixteen at a time. */
	position = 0;
	while (position < length) {
		run = zero_run_length(bytes + position, length - position);

		/* A long run of zeros is one .zero line. */
		if (run >= ZERO_RUN_MINIMUM) {
			zc_buf_printf(out, "\t.zero %lu\n", (unsigned long)run);
			position += run;
			continue;
		}

		/* Other bytes go on one .byte line, which ends early where a long zero run begins. */
		zc_buf_puts(out, "\t.byte ");
		line_count = 0;
		stop = 0;
		while (position < length && line_count < BYTES_PER_LINE && !stop) {
			run = zero_run_length(bytes + position, length - position);
			if (run >= ZERO_RUN_MINIMUM) {
				stop = 1;
				continue;
			}

			if (line_count > 0)
				zc_buf_putc(out, ',');

			zc_buf_printf(out, "0x%02x", (unsigned)bytes[position]);
			position++;
			line_count++;
		}

		zc_buf_putc(out, '\n');
	}
}

/* Writes one pointer word of an object with its symbol and addend, as .quad for a pointer of 8 bytes and .long for one of 4. */
static void
emit_reloc_word(
	const struct ir_module *module,
	const struct ir_data_reloc *reloc,
	struct zc_buf *out)
{
	const struct ir_symbol *target;
	const char *directive;
	uint64_t magnitude;

	/* Names the symbol the pointer points into. */
	target = ir_symbol_at(module, reloc->symbol);

	/* The directive follows the size of a pointer of the target. */
	directive = ".quad";
	if (pointer_size(module) == 4)
		directive = ".long";

	/* A plain address, or the address plus or minus an offset. */
	if (reloc->addend == 0) {
		zc_buf_printf(out, "\t%s %s\n", directive, target->name);
		return;
	}

	if (reloc->addend > 0) {
		magnitude = (uint64_t)reloc->addend;
		zc_buf_printf(out, "\t%s %s+%lu\n", directive, target->name, (unsigned long)magnitude);
		return;
	}

	magnitude = (uint64_t)0 - (uint64_t)reloc->addend;
	zc_buf_printf(out, "\t%s %s-%lu\n", directive, target->name, (unsigned long)magnitude);
}

/* Returns the size of a pointer of the module's target: 4 or 8. */
static unsigned
pointer_size(
	const struct ir_module *module)
{
	return module->target->size[ZC_CT_POINTER];
}

/* Returns the base-2 logarithm of a power-of-two alignment. */
static unsigned
log2_align(
	unsigned align)
{
	unsigned count;
	unsigned value;

	/* An object of no stated alignment is placed anywhere. */
	if (align == 0)
		return 0;

	/* An alignment is a power of two. */
	if ((align & (align - 1)) != 0)
		zc_internal_error(__FILE__, __LINE__, "alignment that is not a power of two");

	/* Counts how often the alignment halves down to one. */
	count = 0;
	value = align;
	while (value > 1) {
		value >>= 1;
		count++;
	}

	/* Succeeded: the exponent. */
	return count;
}

/* "@" or "%" (arm64) */
static const char *
type_marker(
	const struct ir_module *module)
{
	/* The arm64 assembler reads @ as a comment, so its type words start with %. */
	if (module->target->arch == ZC_ARCH_ARM64)
		return "%";

	/* Succeeded: the marker of the other targets. */
	return "@";
}

/*
 * Returns the power of two a function is aligned to, 0 for none.  It is 16
 * bytes; with the no-function-align pass only what the instructions of the
 * CPU need (the assembler does not give that by itself after bytes of inline
 * asm in the function before); and more when an aligned attribute asks.
 */
static unsigned
function_alignment(
	const struct ir_module *module,
	const struct ir_symbol *symbol)
{
	unsigned power;
	unsigned asked;

	/* The default of the level. */
	power = 4;
	if (symbol->func != NULL && (symbol->func->passes & IR_PASS_NO_FUNCTION_ALIGN) != 0) {
		/* The same smallest instructions as the assembler assumes for the target; an x86 one may begin anywhere. */
		switch (module->target->arch) {
		case ZC_ARCH_ARM64:
		case ZC_ARCH_PPC32:
		case ZC_ARCH_PPC64:
			power = 2;
			break;

		case ZC_ARCH_RISCV64:
		case ZC_ARCH_M68K:
			power = 1;
			break;

		default:
			power = 0;
			break;
		}
	}

	/* The attribute raises the alignment and never lowers it. */
	asked = log2_align(symbol->align);
	if (asked > power)
		power = asked;

	/* Succeeded: the alignment. */
	return power;
}

/* Writes the contents of an object: zeros for an empty image, otherwise bytes and pointer words in offset order. */
static void
emit_object_body(
	const struct ir_symbol *symbol,
	const struct ir_module *module,
	struct zc_buf *out)
{
	const struct ir_data *data;
	const struct ir_data_reloc *reloc;
	const struct ir_data_reloc *moving_reloc;
	size_t *order;
	size_t reloc_count;
	size_t order_number;
	size_t scan_number;
	size_t moving;
	uint64_t position;
	uint64_t word_size;

	/* An object with no image is all zeros. */
	data = symbol->data;
	if (data == NULL || data->bytes.length == 0) {
		if (symbol->size != 0)
			zc_buf_printf(out, "\t.zero %lu\n", (unsigned long)symbol->size);

		return;
	}

	/* The image must be as long as the object. */
	if (data->bytes.length != symbol->size)
		zc_internal_error(__FILE__, __LINE__, "object image is not as long as the object");

	/* Puts the pointer words in offset order; an insertion sort keeps equal offsets in the order they were added and is cheap for the usual sorted list. */
	reloc_count = data->relocs.count;
	order = zc_xcalloc(reloc_count + 1, sizeof(size_t));
	for (order_number = 0;
	     order_number < reloc_count;
	     order_number++) {
		moving = order_number;
		moving_reloc = zc_vec_at(&data->relocs, moving);
		scan_number = order_number;

		while (scan_number > 0) {
			reloc = zc_vec_at(&data->relocs, order[scan_number - 1]);
			if (reloc->offset <= moving_reloc->offset)
				break;

			order[scan_number] = order[scan_number - 1];
			scan_number--;
		}

		order[scan_number] = moving;
	}

	/* Writes the bytes between the pointer words and a word of the size of a pointer for each pointer. */
	word_size = pointer_size(module);
	position = 0;
	for (order_number = 0;
	     order_number < reloc_count;
	     order_number++) {
		reloc = zc_vec_at(&data->relocs, order[order_number]);

		/* Two pointer words may not overlap, and one must lie inside the image. */
		if (reloc->offset < position)
			zc_internal_error(__FILE__, __LINE__, "overlapping pointer words in an object");

		if (reloc->offset + word_size > data->bytes.length)
			zc_internal_error(__FILE__, __LINE__, "pointer word past the end of an object");

		emit_bytes(data->bytes.data + position, reloc->offset - position, out);
		emit_reloc_word(module, reloc, out);
		position = reloc->offset + word_size;
	}

	/* Writes the bytes after the last pointer word. */
	emit_bytes(data->bytes.data + position, data->bytes.length - position, out);

	/* Releases the order list. */
	free(order);
}
