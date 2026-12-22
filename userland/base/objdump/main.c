/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD objdump userland command.
 *
 * It writes the file header, section table, symbols, relocations, section
 * contents and the disassembly of ELF files in a form of its own.  The
 * reader (userland/base/common/elf_file.c) checks the file; the decoders
 * (dis.h) turn the bytes of code into text; this file lays the results out.
 */

#include "userland/base/common/elf_file.h"
#include "userland/base/objdump/dis.h"
#include "userland/base/readelf/readelf.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * The parts of a file the command can write, the bits of selected_parts.
 */
#define PART_FILE 0x001
#define PART_SECTIONS 0x002
#define PART_SYMBOLS 0x004
#define PART_DYNAMIC_SYMBOLS 0x008
#define PART_RELOCATIONS 0x010
#define PART_DYNAMIC_RELOCATIONS 0x020
#define PART_CONTENTS 0x040
#define PART_CODE 0x080
#define PART_ALL_CODE 0x100

/*
 * The bytes of one row of the contents of a section, and the bytes of an
 * instruction one row of the disassembly shows.
 */
#define CONTENTS_ROW_BYTES 16
#define CODE_ROW_BYTES 7

/*
 * The width of the hexadecimal bytes of one row of the contents, the groups
 * of four bytes and the spaces between them included.
 */
#define CONTENTS_HEX_WIDTH 35

/*
 * The size of the text of one instruction.
 */
#define INSTRUCTION_TEXT_SIZE 256

/*
 * One symbol that can head a part of the disassembly: a symbol that has a
 * name and a place in a section.
 */
struct code_symbol {
	uint64_t value;
	size_t order;		/* the number in its table, to keep equal values in table order */
	size_t section;		/* the section the symbol is in */
	const char *name;
	int is_tls;		/* a thread-local symbol, whose value is not an address */
	int rank;		/* how well the symbol names an address: 0 a function, 1 another symbol that is not local, 2 a local one */
};

/*
 * One relocation that applies to a section, found in a relocation table that
 * is not loaded.  The relocation itself is read again when it is written.
 */
struct code_relocation {
	uint64_t offset;
	size_t order;		/* the place in the list that was read, to keep equal offsets in table order */
	size_t table;		/* the relocation section */
	size_t index;		/* the entry in that section */
	size_t target;		/* the section the relocation applies to */
};

/*
 * Which parts of each file are written, the bits of PART_*.  It is filled
 * once from the command line and read by every file.
 */
static unsigned selected_parts;

/*
 * The first address and the address after the last one that the contents and
 * the disassembly cover.  They are filled once from the command line and
 * read by every file.
 */
static uint64_t range_start;
static uint64_t range_stop = UINT64_MAX;

static void usage(void);
static int parse_options(int argc, char **argv, int *first_operand);
static int parse_long_option(const char *word);
static int parse_short_options(const char *word);
static int parse_address(const char *text, uint64_t *value);
static int process_file(const char *path, int first);
static int read_whole_file(const char *path, unsigned char **data, size_t *size);
static int show_file(const char *path, const struct elf_file *file);
static void show_file_header(const struct elf_file *file);
static int show_sections(const struct elf_file *file);
static const char *section_flag_words(char *buffer, size_t size, const struct elf_file *file, size_t index);
static int section_has_relocations(const struct elf_file *file, size_t index);
static int show_symbols(const char *path, const struct elf_file *file, uint32_t table_type, const char *heading);
static int show_symbol_table(const char *path, const struct elf_file *file, size_t table, const char *heading);
static int show_relocations(const char *path, const struct elf_file *file, int dynamic);
static int show_relocation_table(const char *path, const struct elf_file *file, size_t table);
static void show_relocation_target(const struct elf_file *file, size_t table, const struct elf_file_relocation *relocation);
static int show_contents(const struct elf_file *file);
static void show_contents_row(const struct elf_file *file, uint64_t address, const unsigned char *bytes, size_t count);
static int show_code(const char *path, const struct elf_file *file, int all);
static int load_code_symbols(const struct elf_file *file, struct code_symbol **symbols, size_t *count);
static int is_mapping_symbol(const struct elf_file *file, const struct elf_file_symbol *symbol, const char *name);
static int load_code_relocations(const struct elf_file *file, struct code_relocation **relocations, size_t *count);
static int compare_code_symbols(const void *left, const void *right);
static int compare_placed_symbols(const void *left, const void *right);
static int compare_code_relocations(const void *left, const void *right);
static void show_code_section(const struct elf_file *file, size_t index, uint64_t low, uint64_t high, const struct objdump_disassembler *decoder, const struct code_symbol *symbols, const struct code_symbol *placed, size_t symbol_count, const struct code_relocation *relocations, size_t relocation_count);
static size_t reference_section(const struct elf_file *file, size_t index, uint64_t address);
static const struct code_symbol *reference_symbol(const struct code_symbol *placed, size_t count, size_t section, uint64_t address);
static void append_reference_name(char *text, size_t size, const struct code_symbol *symbol, uint64_t address);
static size_t next_section_symbol(const struct code_symbol *symbols, size_t count, size_t from, size_t section);
static void show_code_row(uint64_t address, const unsigned char *bytes, size_t count, const char *text);
static int section_has_contents(const struct elf_file_section *section);
static int section_range(const struct elf_file_section *section, uint64_t *low, uint64_t *high);
static const char *name_or_hex(char *buffer, size_t size, const char *name, uint64_t value);
static int address_digits(const struct elf_file *file);

/*
 * Runs the objdump command.
 */
int
main(
	int argc,
	char **argv)
{
	int first_operand;
	int index;
	int failed;
	int status;

	/* Reads the options that choose which parts are written. */
	status = parse_options(argc, argv, &first_operand);
	if (status != 0) {
		usage();

		/* Refuses an option the command does not have. */
		return 2;
	}

	/* A command without an option or without a file has nothing to do. */
	if (selected_parts == 0 || first_operand >= argc) {
		usage();

		/* Reports that the command line chose nothing to write. */
		return 2;
	}

	/* Writes each named file, going on after a file that fails. */
	failed = 0;
	for (index = first_operand;
	     index < argc;
	     index++) {
		status = process_file(argv[index], index == first_operand);
		if (status != 0)
			failed = 1;
	}

	/* A write that failed is a failure of the command, as one of the files is. */
	if (fflush(stdout) != 0 || ferror(stdout) != 0) {
		fprintf(stderr, "objdump: cannot write the standard output\n");
		failed = 1;
	}

	/* Reports whether any file failed. */
	return failed;
}

/* Writes the usage line of the command. */
static void
usage(
	void)
{
	fprintf(stderr, "usage: objdump [-fhtTrRsdD] [--start-address=address] [--stop-address=address] file ...\n");
}

/*
 * Reads the options of the command line into selected_parts and the range.
 *
 * Short options may be bundled (-hs).  The first word that is not an option,
 * or the word after "--", is the first file.  Returns 0, or 1 for an option
 * the command does not have or an address that is not a number.
 */
static int
parse_options(
	int argc,
	char **argv,
	int *first_operand)
{
	int index;
	int status;

	/* Reads the words that start with a dash, which are the options. */
	for (index = 1;
	     index < argc;
	     index++) {
		/* A word that is not an option starts the files. */
		if (argv[index][0] != '-' || argv[index][1] == '\0')
			break;

		/* The word "--" ends the options. */
		if (strcmp(argv[index], "--") == 0) {
			index++;
			break;
		}

		/* Reads a long option or a bundle of short ones. */
		if (argv[index][1] == '-')
			status = parse_long_option(argv[index] + 2);
		else
			status = parse_short_options(argv[index] + 1);
		if (status != 0)
			return 1;
	}

	/* Hands the position of the first file back. */
	*first_operand = index;

	/* Succeeded: every option was known. */
	return 0;
}

/*
 * Reads one long option, the word without its two dashes.
 *
 * The two options of the range carry their address after an equal sign.
 * Returns 0, or 1 for a word that is not an option of the command.
 */
static int
parse_long_option(
	const char *word)
{
	int status;

	/* The first address of the range. */
	if (strncmp(word, "start-address=", 14) == 0) {
		status = parse_address(word + 14, &range_start);

		/* Reports whether the address was a number. */
		return status;
	}

	/* The address after the last one of the range. */
	if (strncmp(word, "stop-address=", 13) == 0) {
		status = parse_address(word + 13, &range_stop);

		/* Reports whether the address was a number. */
		return status;
	}

	/* Refuses a word that is no option. */
	return 1;
}

/*
 * Reads one bundle of short options, the word without its dash.
 *
 * Returns 0, or 1 when a letter is not an option of the command.
 */
static int
parse_short_options(
	const char *word)
{
	const char *letter;

	/* Reads each letter of the bundle as one option. */
	for (letter = word;
	     *letter != '\0';
	     letter++) {
		/* Chooses the part of the file the letter stands for. */
		switch (*letter) {
		case 'f':
			selected_parts |= PART_FILE;
			break;
		case 'h':
			selected_parts |= PART_SECTIONS;
			break;
		case 't':
			selected_parts |= PART_SYMBOLS;
			break;
		case 'T':
			selected_parts |= PART_DYNAMIC_SYMBOLS;
			break;
		case 'r':
			selected_parts |= PART_RELOCATIONS;
			break;
		case 'R':
			selected_parts |= PART_DYNAMIC_RELOCATIONS;
			break;
		case 's':
			selected_parts |= PART_CONTENTS;
			break;
		case 'd':
			selected_parts |= PART_CODE;
			break;
		case 'D':
			selected_parts |= PART_ALL_CODE;
			break;
		default:
			/* Refuses a letter that is no option. */
			return 1;
		}
	}

	/* Succeeded: every letter was a known option. */
	return 0;
}

/*
 * Reads an address of the command line: a number in decimal, or in hexadecimal
 * after "0x".
 *
 * Returns 0 and the value, or 1 when the text is not a number or does not fit
 * in 64 bits.
 */
static int
parse_address(
	const char *text,
	uint64_t *value)
{
	char *end;
	unsigned long long number;

	/* A number starts with a digit: no sign and no blank is allowed. */
	if (text[0] < '0' || text[0] > '9')
		return 1;

	/* Reads the number and sees where it ends. */
	errno = 0;
	number = strtoull(text, &end, 0);
	if (errno != 0)
		return 1;

	/* Anything after the number is a mistake. */
	if (*end != '\0')
		return 1;

	/* Hands the number back. */
	*value = (uint64_t)number;

	/* Succeeded: the text was a number. */
	return 0;
}

/*
 * Reads one file and writes the parts that were asked for.
 *
 * Every file but the first is separated from the one before by an empty line.
 * Returns 0, or 1 when the file cannot be read or is not an ELF file.
 */
static int
process_file(
	const char *path,
	int first)
{
	unsigned char *data;
	size_t size;
	struct elf_file file;
	int error;
	int failed;

	/* Reads the whole file into memory. */
	data = NULL;
	size = 0;
	error = read_whole_file(path, &data, &size);
	if (error != 0) {
		fprintf(stderr, "objdump: %s: %s\n", path, strerror(error));

		/* Reports a file that could not be read. */
		return 1;
	}

	/* Checks the file and reads its tables. */
	error = elf_file_open(data, size, &file);
	if (error != 0) {
		fprintf(stderr, "objdump: %s: not a valid ELF file\n", path);
		free(data);

		/* Reports a file that is not ELF or is damaged. */
		return 1;
	}

	/* Separates the file from the one before. */
	if (!first)
		printf("\n");

	/* Writes the parts that were asked for. */
	failed = show_file(path, &file);

	/* Releases the tables and the bytes of the file. */
	elf_file_close(&file);
	free(data);

	/* Reports whether a part of the file was damaged. */
	return failed;
}

/*
 * Reads a whole file into a new buffer.
 *
 * Returns 0 and the buffer and its size, or the error number of the
 * failure.  The caller frees the buffer.
 */
static int
read_whole_file(
	const char *path,
	unsigned char **data,
	size_t *size)
{
	int descriptor;
	struct stat status;
	unsigned char *buffer;
	size_t done;
	ssize_t count;
	int error;

	/* Opens the file and learns how large it is. */
	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		return errno;

	error = fstat(descriptor, &status);
	if (error != 0) {
		error = errno;
		close(descriptor);

		/* Reports a file whose size is unknown. */
		return error;
	}

	/* Refuses a size that cannot be held in memory. */
	if (status.st_size < 0 || (uintmax_t)status.st_size > SIZE_MAX) {
		close(descriptor);

		/* Reports a file too large for the address space. */
		return EFBIG;
	}

	/* Allocates the buffer; an empty file still gets one byte. */
	buffer = malloc(status.st_size > 0 ? (size_t)status.st_size : 1);
	if (buffer == NULL) {
		close(descriptor);

		/* Reports that the file does not fit in memory. */
		return ENOMEM;
	}

	/* Reads the file until its whole size has arrived. */
	done = 0;
	while (done < (size_t)status.st_size) {
		count = read(descriptor, buffer + done, (size_t)status.st_size - done);
		if (count < 0 && errno == EINTR)
			continue;

		if (count < 0) {
			error = errno;
			free(buffer);
			close(descriptor);

			/* Reports a read that failed. */
			return error;
		}

		if (count == 0) {
			free(buffer);
			close(descriptor);

			/* Reports a file that ended before its size said. */
			return EIO;
		}

		done += (size_t)count;
	}
	close(descriptor);

	/* Hands the buffer to the caller. */
	*data = buffer;
	*size = done;

	/* Succeeded: the file is in memory. */
	return 0;
}

/*
 * Writes the parts of one open file that were asked for, in a fixed order.
 *
 * The first line names the file, its class, byte order and machine.  Returns
 * 0, or 1 when a table of the file was damaged.
 */
static int
show_file(
	const char *path,
	const struct elf_file *file)
{
	const char *machine_name;
	char machine_text[32];
	int failed;
	int status;

	failed = 0;

	/* Introduces the file. */
	machine_name = readelf_name_machine(file->header.machine);
	printf("File: %s (%s, %s-endian, %s)\n",
	       path,
	       file->is64 ? "ELF64" : "ELF32",
	       file->big_endian ? "big" : "little",
	       name_or_hex(machine_text, sizeof(machine_text), machine_name, file->header.machine));

	/* Writes the type, flags and start address. */
	if ((selected_parts & PART_FILE) != 0)
		show_file_header(file);

	/* Writes the section table. */
	if ((selected_parts & PART_SECTIONS) != 0) {
		status = show_sections(file);
		if (status != 0)
			failed = 1;
	}

	/* Writes the static symbol tables. */
	if ((selected_parts & PART_SYMBOLS) != 0) {
		status = show_symbols(path, file, ELF_FILE_SHT_SYMTAB, "Symbols");
		if (status != 0)
			failed = 1;
	}

	/* Writes the dynamic symbol tables. */
	if ((selected_parts & PART_DYNAMIC_SYMBOLS) != 0) {
		status = show_symbols(path, file, ELF_FILE_SHT_DYNSYM, "Dynamic symbols");
		if (status != 0)
			failed = 1;
	}

	/* Writes the relocations of the file that is not yet linked. */
	if ((selected_parts & PART_RELOCATIONS) != 0) {
		status = show_relocations(path, file, 0);
		if (status != 0)
			failed = 1;
	}

	/* Writes the relocations the dynamic linker applies. */
	if ((selected_parts & PART_DYNAMIC_RELOCATIONS) != 0) {
		status = show_relocations(path, file, 1);
		if (status != 0)
			failed = 1;
	}

	/* Writes the bytes of the sections. */
	if ((selected_parts & PART_CONTENTS) != 0) {
		status = show_contents(file);
		if (status != 0)
			failed = 1;
	}

	/* Writes the code, the sections with instructions or all of them. */
	if ((selected_parts & (PART_CODE | PART_ALL_CODE)) != 0) {
		status = show_code(path, file, (selected_parts & PART_ALL_CODE) != 0);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether a table was damaged. */
	return failed;
}

/* Writes the type of the file, its flags and the address where it starts. */
static void
show_file_header(
	const struct elf_file *file)
{
	const char *name;
	char text[32];

	/* The kind of object the file is. */
	switch (file->header.type) {
	case ELF_FILE_ET_REL:
		name = "REL";
		break;
	case ELF_FILE_ET_EXEC:
		name = "EXEC";
		break;
	case ELF_FILE_ET_DYN:
		name = "DYN";
		break;
	case ELF_FILE_ET_CORE:
		name = "CORE";
		break;
	default:
		name = NULL;
		break;
	}
	printf("  type: %s\n", name_or_hex(text, sizeof(text), name, file->header.type));

	/* The processor-specific flags of the file. */
	printf("  flags: 0x%x\n", (unsigned)file->header.flags);

	/* The address where the program starts. */
	printf("  start address: 0x%0*llx\n", address_digits(file), (unsigned long long)file->header.entry);
}

/*
 * Writes the section table, one section to a line.  The empty section of
 * number 0 is left out.
 *
 * Returns 0.
 */
static int
show_sections(
	const struct elf_file *file)
{
	size_t index;
	const struct elf_file_section *section;
	int digits;
	char flags[64];

	digits = address_digits(file);

	/* Writes the heading and the names of the columns. */
	printf("\nSections:\n");
	printf("%-4s%-20s %-8s %-*s %-*s %-8s %-6s %s\n",
	       "Idx", "Name", "Size", digits, "VMA", digits, "LMA", "Offset", "Align", "Flags");

	/* Writes one row for each section. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];

		/* A section of type NULL is a placeholder. */
		if (section->type == ELF_FILE_SHT_NULL)
			continue;

		printf("%-4lu%-20s %08llx %0*llx %0*llx %08llx %-6llu %s\n",
		       (unsigned long)index,
		       elf_file_section_name(file, index),
		       (unsigned long long)section->size,
		       digits, (unsigned long long)section->addr,
		       digits, (unsigned long long)elf_file_section_load_address(file, index),
		       (unsigned long long)section->offset,
		       (unsigned long long)section->addralign,
		       section_flag_words(flags, sizeof(flags), file, index));
	}

	/* Succeeded: the table was written. */
	return 0;
}

/*
 * Writes the flags of a section as words joined by commas, and returns the
 * buffer.
 *
 * ALLOC is SHF_ALLOC, LOAD is ALLOC with bytes in the file, CODE is
 * SHF_EXECINSTR, DATA is ALLOC without CODE, READONLY is without SHF_WRITE and
 * RELOC is a section that a relocation section applies to.  A section that has
 * none of them gets a dash.
 */
static const char *
section_flag_words(
	char *buffer,
	size_t size,
	const struct elf_file *file,
	size_t index)
{
	const struct elf_file_section *section;
	size_t length;
	int alloc;
	int code;
	int count;
	int number;
	const char *words[6];
	size_t position;

	section = &file->sections[index];
	alloc = (section->flags & ELF_FILE_SHF_ALLOC) != 0;
	code = (section->flags & ELF_FILE_SHF_EXECINSTR) != 0;
	count = 0;

	/* Collects the words that apply, in a fixed order. */
	if (alloc)
		words[count++] = "ALLOC";

	if (alloc && section->type != ELF_FILE_SHT_NOBITS)
		words[count++] = "LOAD";

	if (code)
		words[count++] = "CODE";

	if (alloc && !code)
		words[count++] = "DATA";

	if ((section->flags & ELF_FILE_SHF_WRITE) == 0)
		words[count++] = "READONLY";

	if (section_has_relocations(file, index))
		words[count++] = "RELOC";

	/* Joins the words, cutting at the end of the buffer. */
	length = 0;
	for (number = 0;
	     number < count;
	     number++) {
		if (number > 0 && length + 1 < size) {
			buffer[length] = ',';
			length++;
		}

		for (position = 0;
		     words[number][position] != '\0' && length + 1 < size;
		     position++) {
			buffer[length] = words[number][position];
			length++;
		}
	}
	buffer[length] = '\0';

	/* A section without a word is shown by a dash. */
	if (length == 0 && size > 1) {
		buffer[0] = '-';
		buffer[1] = '\0';
	}

	/* Reports the text. */
	return buffer;
}

/* Tells whether a relocation section applies to the section. */
static int
section_has_relocations(
	const struct elf_file *file,
	size_t index)
{
	size_t table;

	/* The empty section is no target. */
	if (index == 0)
		return 0;

	/* Looks for a relocation section whose info names the section. */
	for (table = 0;
	     table < file->section_count;
	     table++) {
		if (file->sections[table].type != ELF_FILE_SHT_REL &&
		    file->sections[table].type != ELF_FILE_SHT_RELA)
			continue;

		if (file->sections[table].info == index)
			return 1;
	}

	/* No relocation section applies to the section. */
	return 0;
}

/*
 * Writes every symbol table of a type, one symbol to a line.
 *
 * Returns 0, or 1 when a table has an entry that cannot be read.
 */
static int
show_symbols(
	const char *path,
	const struct elf_file *file,
	uint32_t table_type,
	const char *heading)
{
	size_t index;
	int failed;
	int status;

	failed = 0;

	/* Writes each table of the type. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		if (file->sections[index].type != table_type)
			continue;

		status = show_symbol_table(path, file, index, heading);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether a table was damaged. */
	return failed;
}

/*
 * Writes one symbol table: the value, a letter for the binding (l local, g
 * global, w weak), a letter for the type (F function, O object, S section, f
 * file, a dash for the others), the section, the size and the name.  The
 * symbol of number 0 is left out.
 *
 * Returns 0, or 1 when an entry cannot be read; the rest of the table is then
 * left out.
 */
static int
show_symbol_table(
	const char *path,
	const struct elf_file *file,
	size_t table,
	const char *heading)
{
	size_t count;
	size_t index;
	struct elf_file_symbol symbol;
	int digits;
	int error;
	char bind_letter;
	char type_letter;
	char section_text[32];
	const char *section_name;
	const char *name;

	digits = address_digits(file);
	count = elf_file_entry_count(file, table);

	/* Writes the heading. */
	printf("\n%s:\n", heading);

	/* Writes one row for each symbol after the empty one. */
	for (index = 1;
	     index < count;
	     index++) {
		error = elf_file_symbol(file, table, index, &symbol);
		if (error != 0) {
			fprintf(stderr, "objdump: %s: damaged symbol %lu of '%s'\n", path,
				(unsigned long)index, elf_file_section_name(file, table));

			/* Reports a symbol that cannot be read. */
			return 1;
		}

		/* Chooses the letter of the binding. */
		switch (symbol.bind) {
		case ELF_FILE_STB_LOCAL:
			bind_letter = 'l';
			break;
		case ELF_FILE_STB_GLOBAL:
			bind_letter = 'g';
			break;
		case ELF_FILE_STB_WEAK:
			bind_letter = 'w';
			break;
		default:
			bind_letter = '?';
			break;
		}

		/* Chooses the letter of the type. */
		switch (symbol.type) {
		case ELF_FILE_STT_FUNC:
			type_letter = 'F';
			break;
		case ELF_FILE_STT_OBJECT:
			type_letter = 'O';
			break;
		case ELF_FILE_STT_SECTION:
			type_letter = 'S';
			break;
		case ELF_FILE_STT_FILE:
			type_letter = 'f';
			break;
		default:
			type_letter = '-';
			break;
		}

		/* Names the section the symbol is in, or the special value it holds. */
		if (symbol.shndx == ELF_FILE_SHN_UNDEF) {
			section_name = "*UND*";
		} else if (symbol.shndx < file->section_count) {
			section_name = elf_file_section_name(file, symbol.shndx);
		} else if (symbol.shndx == ELF_FILE_SHN_ABS) {
			section_name = "*ABS*";
		} else if (symbol.shndx == ELF_FILE_SHN_COMMON) {
			section_name = "*COM*";
		} else {
			snprintf(section_text, sizeof(section_text), "*0x%x*", (unsigned)symbol.shndx);
			section_name = section_text;
		}

		/* A section symbol has no name of its own, so it is named by its section. */
		if (symbol.type == ELF_FILE_STT_SECTION && symbol.shndx < file->section_count) {
			name = elf_file_section_name(file, symbol.shndx);
		} else {
			/* Reads the name from the string table the table links to. */
			name = elf_file_string(file, file->sections[table].link, symbol.name);
			if (name == NULL)
				name = "<invalid>";
		}

		printf("%0*llx %c %c %-12s %08llx %s\n",
		       digits, (unsigned long long)symbol.value,
		       bind_letter,
		       type_letter,
		       section_name,
		       (unsigned long long)symbol.size,
		       name);
	}

	/* Succeeded: the table was written. */
	return 0;
}

/*
 * Writes the relocation tables that are not loaded (dynamic is 0, the
 * relocations of an object a linker will still read) or that are loaded
 * (dynamic is 1, the ones the dynamic linker applies).
 *
 * Returns 0, or 1 when a table has an entry that cannot be read.
 */
static int
show_relocations(
	const char *path,
	const struct elf_file *file,
	int dynamic)
{
	size_t index;
	int failed;
	int loaded;
	int status;

	failed = 0;

	/* Writes each relocation table of the kind that was asked for. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		if (file->sections[index].type != ELF_FILE_SHT_REL &&
		    file->sections[index].type != ELF_FILE_SHT_RELA)
			continue;

		loaded = (file->sections[index].flags & ELF_FILE_SHF_ALLOC) != 0;
		if (loaded != dynamic)
			continue;

		status = show_relocation_table(path, file, index);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether a table was damaged. */
	return failed;
}

/*
 * Writes one relocation table, one entry to a line: the offset, the type and
 * the symbol with the addend.  The heading names the section the relocations
 * apply to, or the table itself when it names none.
 *
 * Returns 0, or 1 when an entry cannot be read; the rest of the table is then
 * left out.
 */
static int
show_relocation_table(
	const char *path,
	const struct elf_file *file,
	size_t table)
{
	size_t count;
	size_t index;
	size_t target;
	struct elf_file_relocation relocation;
	int digits;
	int error;
	char type_text[40];
	const char *type_name;

	digits = address_digits(file);
	count = elf_file_entry_count(file, table);

	/* Names the section the relocations apply to. */
	target = table;
	if (file->sections[table].info != 0 && file->sections[table].info < file->section_count)
		target = file->sections[table].info;

	/* Writes the heading. */
	printf("\nRelocations for [%s]:\n", elf_file_section_name(file, target));

	/* Writes one row for each relocation. */
	for (index = 0;
	     index < count;
	     index++) {
		error = elf_file_relocation(file, table, index, &relocation);
		if (error != 0) {
			fprintf(stderr, "objdump: %s: damaged relocation %lu of '%s'\n", path,
				(unsigned long)index, elf_file_section_name(file, table));

			/* Reports a relocation that cannot be read. */
			return 1;
		}

		type_name = readelf_name_relocation(file->header.machine, relocation.type);
		printf("%0*llx %-24s ",
		       digits, (unsigned long long)relocation.offset,
		       name_or_hex(type_text, sizeof(type_text), type_name, relocation.type));
		show_relocation_target(file, table, &relocation);
		printf("\n");
	}

	/* Succeeded: the table was written. */
	return 0;
}

/*
 * Writes the target of a relocation, without a newline: the name of the
 * symbol, then the addend as "+0x.." or "-0x..".  An addend of 0 is left out
 * when there is a symbol, and a relocation with neither symbol nor addend is
 * a dash.
 */
static void
show_relocation_target(
	const struct elf_file *file,
	size_t table,
	const struct elf_file_relocation *relocation)
{
	struct elf_file_symbol symbol;
	size_t symbol_table;
	const char *name;
	int error;

	symbol_table = file->sections[table].link;

	/* Names the symbol the relocation refers to; symbol 0 is no symbol. */
	name = "";
	if (relocation->symbol != 0) {
		error = elf_file_symbol(file, symbol_table, relocation->symbol, &symbol);
		if (error != 0) {
			name = "<invalid>";
		} else if (symbol.type == ELF_FILE_STT_SECTION && symbol.shndx < file->section_count) {
			/* A section symbol is named by the section it stands for. */
			name = elf_file_section_name(file, symbol.shndx);
		} else {
			name = elf_file_string(file, file->sections[symbol_table].link, symbol.name);
			if (name == NULL)
				name = "<invalid>";
		}
	}

	/* A table without addends and a relocation without a symbol has nothing to show. */
	if (!relocation->has_addend && name[0] == '\0') {
		printf("-");
		return;
	}

	/* Without an addend only the symbol is shown. */
	if (!relocation->has_addend) {
		printf("%s", name);
		return;
	}

	/* An addend of 0 on a symbol adds nothing. */
	if (relocation->addend == 0 && name[0] != '\0') {
		printf("%s", name);
		return;
	}

	/* A relocation without a symbol shows the addend alone. */
	if (name[0] == '\0') {
		if (relocation->addend >= 0)
			printf("0x%llx", (unsigned long long)relocation->addend);
		else
			printf("-0x%llx", (unsigned long long)0 - (unsigned long long)relocation->addend);

		return;
	}

	/* The addend follows the name; a negative one is written by its size. */
	if (relocation->addend >= 0)
		printf("%s+0x%llx", name, (unsigned long long)relocation->addend);
	else
		printf("%s-0x%llx", name, (unsigned long long)0 - (unsigned long long)relocation->addend);
}

/*
 * Writes the bytes of every section that has contents, 16 bytes to a row,
 * inside the range.
 *
 * Returns 0.
 */
static int
show_contents(
	const struct elf_file *file)
{
	size_t index;
	const struct elf_file_section *section;
	const unsigned char *bytes;
	uint64_t low;
	uint64_t high;
	uint64_t position;
	size_t count;

	/* Writes each section that has contents and a part inside the range. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];

		if (!section_has_contents(section))
			continue;

		if (!section_range(section, &low, &high))
			continue;

		/* Writes the heading, then the rows from the first byte of the range. */
		printf("\nContents of section %s:\n", elf_file_section_name(file, index));
		bytes = file->data + section->offset;
		for (position = low;
		     position < high;
		     position += count) {
			count = CONTENTS_ROW_BYTES;
			if (high - position < count)
				count = (size_t)(high - position);

			show_contents_row(file, section->addr + position, bytes + position, count);
		}
	}

	/* Succeeded: every section was written. */
	return 0;
}

/*
 * Writes one row of the contents: the address, the bytes in four groups of
 * four, and the bytes as characters, a dot for each that is not printable.
 */
static void
show_contents_row(
	const struct elf_file *file,
	uint64_t address,
	const unsigned char *bytes,
	size_t count)
{
	char hex[CONTENTS_HEX_WIDTH + 1];
	char characters[CONTENTS_ROW_BYTES + 1];
	size_t length;
	size_t index;

	length = 0;

	/* Writes the hexadecimal digits, a space after each group of four bytes. */
	for (index = 0;
	     index < CONTENTS_ROW_BYTES;
	     index++) {
		if (index > 0 && index % 4 == 0) {
			hex[length] = ' ';
			length++;
		}

		if (index < count)
			snprintf(hex + length, 3, "%02x", (unsigned)bytes[index]);
		else
			snprintf(hex + length, 3, "  ");

		length += 2;
	}
	hex[length] = '\0';

	/* Writes the bytes as characters. */
	for (index = 0;
	     index < count;
	     index++) {
		if (bytes[index] >= 0x20 && bytes[index] <= 0x7e)
			characters[index] = (char)bytes[index];
		else
			characters[index] = '.';
	}
	characters[count] = '\0';

	/* Puts the three columns together. */
	printf("%0*llx  %s  %s\n", address_digits(file), (unsigned long long)address, hex, characters);
}

/*
 * Writes the code of the file: the sections that hold instructions, or every
 * section that has contents when all is 1.
 *
 * Returns 0, or 1 when the symbols or relocations could not be read.
 */
static int
show_code(
	const char *path,
	const struct elf_file *file,
	int all)
{
	struct code_symbol *symbols;
	struct code_symbol *placed;
	struct code_relocation *relocations;
	size_t symbol_count;
	size_t relocation_count;
	const struct objdump_disassembler *decoder;
	const struct elf_file_section *section;
	size_t index;
	uint64_t low;
	uint64_t high;
	int error;

	symbols = NULL;
	placed = NULL;
	relocations = NULL;
	symbol_count = 0;
	relocation_count = 0;

	/* Reads the symbols that head the parts of the code. */
	error = load_code_symbols(file, &symbols, &symbol_count);
	if (error != 0) {
		fprintf(stderr, "objdump: %s: out of memory\n", path);

		/* Reports that the symbols could not be held. */
		return 1;
	}

	/* Copies them in the order of their sections, to name the address a branch or a PC-relative operand names. */
	if (symbol_count > 0) {
		placed = malloc(symbol_count * sizeof(*placed));
		if (placed == NULL) {
			fprintf(stderr, "objdump: %s: out of memory\n", path);
			free(symbols);

			/* Reports that the copy could not be held. */
			return 1;
		}

		memcpy(placed, symbols, symbol_count * sizeof(*placed));
		qsort(placed, symbol_count, sizeof(*placed), compare_placed_symbols);
	}

	/* Reads the relocations, which are written beneath the instruction they fall in. */
	if ((selected_parts & PART_RELOCATIONS) != 0) {
		error = load_code_relocations(file, &relocations, &relocation_count);
		if (error != 0) {
			fprintf(stderr, "objdump: %s: out of memory\n", path);
			free(symbols);
			free(placed);

			/* Reports that the relocations could not be held. */
			return 1;
		}
	}

	decoder = objdump_disassembler_for(file->header.machine, file->is64);

	/* Writes each section that was asked for and has a part inside the range. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];

		if (!section_has_contents(section))
			continue;

		if (!all && (section->flags & ELF_FILE_SHF_EXECINSTR) == 0)
			continue;

		if (!section_range(section, &low, &high))
			continue;

		show_code_section(file, index, low, high, decoder, symbols, placed, symbol_count, relocations, relocation_count);
	}

	/* Releases the lists. */
	free(symbols);
	free(placed);
	free(relocations);

	/* Succeeded: the code was written. */
	return 0;
}

/*
 * Reads the symbols that can head a part of the code, sorted by value: those
 * that have a name and are in a section, other than section and file symbols.
 * They come from the static symbol table, or from the dynamic one when the
 * file has no static one.
 *
 * Returns 0 and the list, which the caller frees, or ENOMEM.  A table that
 * cannot be read ends the list at the symbol before it.
 */
static int
load_code_symbols(
	const struct elf_file *file,
	struct code_symbol **symbols,
	size_t *count)
{
	size_t table;
	size_t index;
	size_t entries;
	size_t used;
	struct code_symbol *list;
	struct elf_file_symbol symbol;
	const char *name;
	int error;

	/* Looks for the static symbol table, then the dynamic one. */
	table = file->section_count;
	for (index = 0;
	     index < file->section_count;
	     index++) {
		if (file->sections[index].type == ELF_FILE_SHT_SYMTAB) {
			table = index;
			break;
		}
	}

	if (table == file->section_count) {
		for (index = 0;
		     index < file->section_count;
		     index++) {
			if (file->sections[index].type == ELF_FILE_SHT_DYNSYM) {
				table = index;
				break;
			}
		}
	}

	/* A file without a symbol table has no heads. */
	if (table == file->section_count) {
		*symbols = NULL;
		*count = 0;

		/* Succeeded: there is nothing to read. */
		return 0;
	}

	/* Allocates room for every entry of the table. */
	entries = elf_file_entry_count(file, table);
	if (entries == 0) {
		*symbols = NULL;
		*count = 0;

		/* Succeeded: the table is empty. */
		return 0;
	}

	if (entries > SIZE_MAX / sizeof(*list))
		return ENOMEM;

	list = malloc(entries * sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* Keeps each symbol that can head a part of the code. */
	used = 0;
	for (index = 1;
	     index < entries;
	     index++) {
		error = elf_file_symbol(file, table, index, &symbol);
		if (error != 0)
			break;

		if (symbol.type == ELF_FILE_STT_SECTION || symbol.type == ELF_FILE_STT_FILE)
			continue;

		if (symbol.shndx == ELF_FILE_SHN_UNDEF || symbol.shndx >= file->section_count)
			continue;

		name = elf_file_string(file, file->sections[table].link, symbol.name);
		if (name == NULL || name[0] == '\0')
			continue;

		/* A mapping symbol marks where code or data starts and names nothing. */
		if (is_mapping_symbol(file, &symbol, name))
			continue;

		list[used].value = symbol.value;
		list[used].order = index;
		list[used].section = symbol.shndx;
		list[used].name = name;
		list[used].is_tls = 0;
		if (symbol.type == ELF_FILE_STT_TLS)
			list[used].is_tls = 1;

		/* A function names its address best, then a symbol that is not local, as GNU objdump prefers. */
		list[used].rank = 2;
		if (symbol.type == ELF_FILE_STT_FUNC)
			list[used].rank = 0;
		else if (symbol.bind != ELF_FILE_STB_LOCAL)
			list[used].rank = 1;

		used++;
	}

	/* Puts the symbols in the order of their values. */
	qsort(list, used, sizeof(*list), compare_code_symbols);

	/* Hands the list to the caller. */
	*symbols = list;
	*count = used;

	/* Succeeded: the list was read. */
	return 0;
}

/*
 * Reads the relocations of the relocation sections that are not loaded, each
 * with the section it applies to, sorted by that section and the offset.
 *
 * Returns 0 and the list, which the caller frees, or ENOMEM.  An entry that
 * cannot be read ends its table.
 */
static int
load_code_relocations(
	const struct elf_file *file,
	struct code_relocation **relocations,
	size_t *count)
{
	size_t table;
	size_t index;
	size_t entries;
	size_t total;
	size_t used;
	struct code_relocation *list;
	struct elf_file_relocation relocation;
	int error;

	/* Counts the entries of every table that applies to a section. */
	total = 0;
	for (table = 0;
	     table < file->section_count;
	     table++) {
		if (file->sections[table].type != ELF_FILE_SHT_REL &&
		    file->sections[table].type != ELF_FILE_SHT_RELA)
			continue;

		if ((file->sections[table].flags & ELF_FILE_SHF_ALLOC) != 0)
			continue;

		if (file->sections[table].info == 0 || file->sections[table].info >= file->section_count)
			continue;

		entries = elf_file_entry_count(file, table);
		if (entries > SIZE_MAX - total)
			return ENOMEM;

		total += entries;
	}

	/* A file without such a table has no list. */
	if (total == 0) {
		*relocations = NULL;
		*count = 0;

		/* Succeeded: there is nothing to read. */
		return 0;
	}

	/* Allocates room for every entry. */
	if (total > SIZE_MAX / sizeof(*list))
		return ENOMEM;

	list = malloc(total * sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* Reads the entries of each table. */
	used = 0;
	for (table = 0;
	     table < file->section_count;
	     table++) {
		if (file->sections[table].type != ELF_FILE_SHT_REL &&
		    file->sections[table].type != ELF_FILE_SHT_RELA)
			continue;

		if ((file->sections[table].flags & ELF_FILE_SHF_ALLOC) != 0)
			continue;

		if (file->sections[table].info == 0 || file->sections[table].info >= file->section_count)
			continue;

		entries = elf_file_entry_count(file, table);
		for (index = 0;
		     index < entries;
		     index++) {
			error = elf_file_relocation(file, table, index, &relocation);
			if (error != 0)
				break;

			list[used].offset = relocation.offset;
			list[used].order = used;
			list[used].table = table;
			list[used].index = index;
			list[used].target = file->sections[table].info;
			used++;
		}
	}

	/* Puts the relocations in the order of the section and the offset. */
	qsort(list, used, sizeof(*list), compare_code_relocations);

	/* Hands the list to the caller. */
	*relocations = list;
	*count = used;

	/* Succeeded: the list was read. */
	return 0;
}

/*
 * Tells whether a symbol is a mapping symbol of the arm64 or RISC-V ELF ABI
 * ($x, $d and the like, with a suffix after them or not): a local symbol
 * whose name starts with '$', which marks the start of code or data.
 *
 * Values referenced: [AAELF64] "Mapping symbols" ($x and $d, with an optional
 * "." and suffix), [RVPSABI] "Mapping Symbol" ($x, $d, and $x followed by an
 * ISA string).
 */
static int
is_mapping_symbol(
	const struct elf_file *file,
	const struct elf_file_symbol *symbol,
	const char *name)
{
	/* Only the arm64 and RISC-V ABIs have mapping symbols. */
	if (file->header.machine != ELF_FILE_EM_AARCH64 && file->header.machine != ELF_FILE_EM_RISCV)
		return 0;

	/* A mapping symbol is local, has no type and starts with '$'. */
	if (symbol->bind != ELF_FILE_STB_LOCAL || symbol->type != ELF_FILE_STT_NOTYPE)
		return 0;

	if (name[0] != '$')
		return 0;

	/* Succeeded: the symbol only marks the kind of the bytes. */
	return 1;
}

/* Orders two symbols by value, then by their number in the table. */
static int
compare_code_symbols(
	const void *left,
	const void *right)
{
	const struct code_symbol *first;
	const struct code_symbol *second;

	first = left;
	second = right;

	/* The lower value comes first. */
	if (first->value < second->value)
		return -1;

	if (first->value > second->value)
		return 1;

	/* Equal values keep the order of the table. */
	if (first->order < second->order)
		return -1;

	if (first->order > second->order)
		return 1;

	/* The two symbols are the same one. */
	return 0;
}

/* Orders two symbols by their section, then by value, then by their number in the table. */
static int
compare_placed_symbols(
	const void *left,
	const void *right)
{
	const struct code_symbol *first;
	const struct code_symbol *second;
	int order;

	first = left;
	second = right;

	/* The lower section comes first. */
	if (first->section < second->section)
		return -1;

	if (first->section > second->section)
		return 1;

	/* Inside a section the order is that of the values. */
	order = compare_code_symbols(left, right);

	/* Reports the order of the values. */
	return order;
}

/* Orders two relocations by the section they apply to, the offset, then the order they were read. */
static int
compare_code_relocations(
	const void *left,
	const void *right)
{
	const struct code_relocation *first;
	const struct code_relocation *second;

	first = left;
	second = right;

	/* The lower section comes first. */
	if (first->target < second->target)
		return -1;

	if (first->target > second->target)
		return 1;

	/* Inside a section the lower offset comes first. */
	if (first->offset < second->offset)
		return -1;

	if (first->offset > second->offset)
		return 1;

	/* Equal offsets keep the order they were read in. */
	if (first->order < second->order)
		return -1;

	if (first->order > second->order)
		return 1;

	/* The two relocations are the same one. */
	return 0;
}

/*
 * Writes the code of one section inside the range [low, high) of its bytes.
 *
 * A symbol at or before an instruction heads it with an empty line and
 * "address <name>:".  An instruction is one row (more when its bytes do not
 * fit in one).  The decoder turns the bytes into text; a byte it refuses is
 * written as ".byte 0x..".  An address the instruction names (the target of a
 * branch, or the place a PC-relative operand points to) is followed by
 * " <name>" or " <name+0x..>" after the symbol at or before it in its section.
 * A relocation that falls inside the instruction is written beneath it.
 */
static void
show_code_section(
	const struct elf_file *file,
	size_t index,
	uint64_t low,
	uint64_t high,
	const struct objdump_disassembler *decoder,
	const struct code_symbol *symbols,
	const struct code_symbol *placed,
	size_t symbol_count,
	const struct code_relocation *relocations,
	size_t relocation_count)
{
	const struct elf_file_section *section;
	const unsigned char *bytes;
	uint64_t position;
	uint64_t address;
	size_t remaining;
	size_t consumed;
	size_t symbol_cursor;
	size_t relocation_cursor;
	int heading;
	int digits;
	int status;
	char text[INSTRUCTION_TEXT_SIZE];
	char type_text[40];
	const char *type_name;
	struct elf_file_relocation relocation;
	struct objdump_reference reference;
	const struct code_symbol *named;
	size_t named_section;
	int error;

	section = &file->sections[index];
	bytes = file->data + section->offset;
	digits = address_digits(file);

	printf("\nDisassembly of section %s:\n", elf_file_section_name(file, index));

	/* Starts at the first symbol of the section that is not before the range. */
	symbol_cursor = next_section_symbol(symbols, symbol_count, 0, index);
	while (symbol_cursor < symbol_count && symbols[symbol_cursor].value < section->addr + low)
		symbol_cursor = next_section_symbol(symbols, symbol_count, symbol_cursor + 1, index);

	/* Starts at the first relocation that applies to the section. */
	relocation_cursor = 0;
	while (relocation_cursor < relocation_count && relocations[relocation_cursor].target != index)
		relocation_cursor++;

	/* Writes one instruction at a time until the range ends. */
	position = low;
	while (position < high) {
		address = section->addr + position;

		/* Writes the head of each symbol that is at or before the instruction. */
		heading = 0;
		while (symbol_cursor < symbol_count && symbols[symbol_cursor].value <= address) {
			if (!heading)
				printf("\n");

			heading = 1;
			printf("%0*llx <%s>:\n", digits, (unsigned long long)symbols[symbol_cursor].value,
			       symbols[symbol_cursor].name);
			symbol_cursor = next_section_symbol(symbols, symbol_count, symbol_cursor + 1, index);
		}

		/* Asks the decoder for the instruction at this place. */
		remaining = (size_t)(high - position);
		consumed = 0;
		reference.has_address = 0;
		status = decoder->decode(bytes + position, remaining, address, text, sizeof(text), &consumed, &reference);

		/* A byte the decoder refuses, or an answer that cannot be true, is data. */
		if (status != 0 || consumed == 0 || consumed > remaining) {
			snprintf(text, sizeof(text), ".byte 0x%02x", (unsigned)bytes[position]);
			consumed = 1;
			reference.has_address = 0;
		}

		/* Names the address the instruction names after the symbol at or before it. */
		if (reference.has_address != 0) {
			named_section = reference_section(file, index, reference.address);
			named = reference_symbol(placed, symbol_count, named_section, reference.address);
			if (named != NULL)
				append_reference_name(text, sizeof(text), named, reference.address);
		}

		show_code_row(address, bytes + position, consumed, text);

		/* Skips the relocations that lie before this instruction. */
		while (relocation_cursor < relocation_count &&
		       relocations[relocation_cursor].target == index &&
		       relocations[relocation_cursor].offset < position)
			relocation_cursor++;

		/* Writes the relocations that lie inside this instruction. */
		while (relocation_cursor < relocation_count &&
		       relocations[relocation_cursor].target == index &&
		       relocations[relocation_cursor].offset - position < consumed) {
			error = elf_file_relocation(file, relocations[relocation_cursor].table,
						    relocations[relocation_cursor].index, &relocation);
			if (error == 0) {
				type_name = readelf_name_relocation(file->header.machine, relocation.type);
				printf("\t\t\t%llx: %s\t", (unsigned long long)relocation.offset,
				       name_or_hex(type_text, sizeof(type_text), type_name, relocation.type));
				show_relocation_target(file, relocations[relocation_cursor].table, &relocation);
				printf("\n");
			}

			relocation_cursor++;
		}

		position += consumed;
	}
}

/*
 * Finds the section an address that an instruction of the section index names
 * is in: in a relocatable file, where every section starts at 0, only that
 * section; in any other file, that section or else the loaded section whose
 * range holds the address.  Returns the section, or the section count when
 * none holds it.
 */
static size_t
reference_section(
	const struct elf_file *file,
	size_t index,
	uint64_t address)
{
	const struct elf_file_section *section;
	size_t candidate;

	/* The section of the instruction holds the address. */
	section = &file->sections[index];
	if (address >= section->addr && address - section->addr < section->size)
		return index;

	/* In a relocatable file no other section has addresses of its own. */
	if (file->header.type == ELF_FILE_ET_REL)
		return file->section_count;

	/* Looks for the loaded section that holds the address. */
	for (candidate = 0;
	     candidate < file->section_count;
	     candidate++) {
		section = &file->sections[candidate];
		if ((section->flags & ELF_FILE_SHF_ALLOC) == 0)
			continue;

		if (address >= section->addr && address - section->addr < section->size)
			return candidate;
	}

	/* No section holds the address. */
	return file->section_count;
}

/*
 * Finds the symbol of a section that an address is at or after: the one of the
 * highest value not above the address, and of those a function first, then
 * a symbol that is not local, then the last in the table, as GNU objdump
 * prefers.  A thread-local symbol is passed over.  placed is sorted by
 * section and value.  Returns the symbol, or NULL when the section has none
 * at or before the address.
 */
static const struct code_symbol *
reference_symbol(
	const struct code_symbol *placed,
	size_t count,
	size_t section,
	uint64_t address)
{
	const struct code_symbol *best;
	size_t low;
	size_t high;
	size_t middle;

	/* Finds the first symbol that comes after the address in the order of sections and values. */
	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2;
		if (placed[middle].section < section ||
		    (placed[middle].section == section && placed[middle].value <= address))
			low = middle + 1;
		else
			high = middle;
	}

	/* Steps back over the thread-local symbols to the last one of the section at or before the address. */
	best = NULL;
	while (low > 0) {
		low--;
		if (placed[low].section != section)
			return NULL;

		if (placed[low].is_tls == 0) {
			best = &placed[low];
			break;
		}
	}

	/* The section has no symbol at or before the address. */
	if (best == NULL)
		return NULL;

	/* Of the symbols of the same value, takes the one that names the address best, the last in the table on a tie. */
	while (low > 0) {
		low--;
		if (placed[low].section != section || placed[low].value != best->value)
			break;

		if (placed[low].is_tls == 0 && placed[low].rank < best->rank)
			best = &placed[low];
	}

	/* Succeeded: the symbol. */
	return best;
}

/*
 * Appends " <name>" to the text of an instruction, or " <name+0x..>" with the
 * distance of the address from the symbol.  A text that has no room left is
 * cut, as the decoder's text is.
 */
static void
append_reference_name(
	char *text,
	size_t size,
	const struct code_symbol *symbol,
	uint64_t address)
{
	size_t length;

	/* Writes after the text that is there. */
	length = strlen(text);
	if (length + 1 >= size)
		return;

	if (address == symbol->value)
		snprintf(text + length, size - length, " <%s>", symbol->name);
	else
		snprintf(text + length, size - length, " <%s+0x%llx>", symbol->name, (unsigned long long)(address - symbol->value));
}

/*
 * Finds the first symbol at or after a place in the list that is in a
 * section.  Returns its place, or count when there is none.
 */
static size_t
next_section_symbol(
	const struct code_symbol *symbols,
	size_t count,
	size_t from,
	size_t section)
{
	size_t index;

	/* Looks at each symbol from the place on. */
	for (index = from;
	     index < count;
	     index++) {
		if (symbols[index].section == section)
			return index;
	}

	/* No symbol of the section is left. */
	return count;
}

/*
 * Writes the row of one instruction: "    address:", a tab, up to seven bytes
 * in hexadecimal padded to the width of seven, a tab and the text.  Bytes
 * that do not fit follow on rows of their own, with the address of their
 * first byte and no text.
 */
static void
show_code_row(
	uint64_t address,
	const unsigned char *bytes,
	size_t count,
	const char *text)
{
	size_t done;
	size_t row;
	size_t index;

	/* Writes the first row: the bytes padded to seven, then the text. */
	row = count;
	if (row > CODE_ROW_BYTES)
		row = CODE_ROW_BYTES;

	printf("    %llx:\t", (unsigned long long)address);
	for (index = 0;
	     index < CODE_ROW_BYTES;
	     index++) {
		if (index < row)
			printf("%02x ", (unsigned)bytes[index]);
		else
			printf("   ");
	}
	printf("\t%s\n", text);

	/* Writes the rows of the bytes that did not fit. */
	done = row;
	while (done < count) {
		row = count - done;
		if (row > CODE_ROW_BYTES)
			row = CODE_ROW_BYTES;

		printf("    %llx:\t", (unsigned long long)(address + done));
		for (index = 0;
		     index < row;
		     index++) {
			if (index > 0)
				printf(" ");

			printf("%02x", (unsigned)bytes[done + index]);
		}
		printf("\n");

		done += row;
	}
}

/*
 * Tells whether the bytes of a section are worth writing: the section has
 * bytes in the file, and is not a table that is only for the link (the static
 * symbols and their index, and the strings and relocations that are not
 * loaded), which the other options write.
 */
static int
section_has_contents(
	const struct elf_file_section *section)
{
	/* A section without bytes in the file has nothing to write. */
	if (section->type == ELF_FILE_SHT_NULL || section->type == ELF_FILE_SHT_NOBITS)
		return 0;

	if (section->size == 0)
		return 0;

	/* The static symbols and their index are written by -t. */
	if (section->type == ELF_FILE_SHT_SYMTAB || section->type == ELF_FILE_SHT_SYMTAB_SHNDX)
		return 0;

	/* The strings and relocations that are not loaded are for the linker. */
	if ((section->flags & ELF_FILE_SHF_ALLOC) == 0 &&
	    (section->type == ELF_FILE_SHT_STRTAB ||
	     section->type == ELF_FILE_SHT_REL ||
	     section->type == ELF_FILE_SHT_RELA))
		return 0;

	/* Every other section is worth writing. */
	return 1;
}

/*
 * Finds the part of a section that is inside the range of the command line,
 * as offsets from the start of its bytes: [low, high).
 *
 * Returns 1 and the offsets, or 0 when no byte of the section is inside.
 */
static int
section_range(
	const struct elf_file_section *section,
	uint64_t *low,
	uint64_t *high)
{
	uint64_t first;
	uint64_t last;

	/* A range that ends at or before the section's address holds none of it. */
	if (range_stop <= section->addr)
		return 0;

	/* The first byte is the section's first, or the one at the range's start. */
	first = 0;
	if (range_start > section->addr)
		first = range_start - section->addr;

	/* The last is the section's last, or the one before the range's end. */
	last = section->size;
	if (range_stop - section->addr < last)
		last = range_stop - section->addr;

	/* Nothing is left when the first byte is not before the last. */
	if (first >= last)
		return 0;

	/* Hands the offsets back. */
	*low = first;
	*high = last;

	/* Succeeded: some bytes of the section are inside. */
	return 1;
}

/*
 * Returns the name when there is one, otherwise the number as "0x" and
 * hexadecimal, written into the buffer.
 */
static const char *
name_or_hex(
	char *buffer,
	size_t size,
	const char *name,
	uint64_t value)
{
	/* A known value is written by its name. */
	if (name != NULL)
		return name;

	/* An unknown value is written as the number itself. */
	snprintf(buffer, size, "0x%llx", (unsigned long long)value);

	/* Reports the text. */
	return buffer;
}

/* Returns the number of hexadecimal digits of an address of the file's class. */
static int
address_digits(
	const struct elf_file *file)
{
	/* A 64-bit file has 16 digits to an address, a 32-bit file 8. */
	if (file->is64)
		return 16;

	/* Reports the width for a 32-bit file. */
	return 8;
}
