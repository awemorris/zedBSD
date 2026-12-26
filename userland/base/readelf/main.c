/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD readelf userland command.
 *
 * It writes the headers, sections, segments, symbols, relocations, dynamic
 * array and notes of ELF files in a fixed-width form of its own.  The
 * reader (userland/base/common/elf_file.c) checks the file; this file only
 * turns what it returns into text.
 */

#include "userland/base/common/elf_file.h"
#include "userland/base/readelf/readelf.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "include/kern/os-name.h"

/*
 * The parts of a file the command can write, the bits of selected_parts.
 */
#define PART_HEADER 0x01
#define PART_SECTIONS 0x02
#define PART_SEGMENTS 0x04
#define PART_SYMBOLS 0x08
#define PART_DYNAMIC_SYMBOLS 0x10
#define PART_RELOCATIONS 0x20
#define PART_DYNAMIC 0x40
#define PART_NOTES 0x80
#define PART_ALL (PART_HEADER | PART_SECTIONS | PART_SEGMENTS | PART_SYMBOLS | PART_RELOCATIONS | PART_DYNAMIC | PART_NOTES)

/*
 * The width of the column of an entry name in the file header, the name and
 * its colon included.
 */
#define HEADER_NAME_WIDTH 24

/*
 * An index that names no section, for a section that has no companion.
 */
#define NO_SECTION ((size_t)-1)

/*
 * One letter of the flags column of the section table and the bit of
 * sh_flags it stands for.
 */
struct flag_letter {
	uint64_t bit;
	char letter;
};

/*
 * Which parts of each file are written, the bits of PART_*.  It is filled
 * once from the command line and read by every file.
 */
static unsigned selected_parts;

/*
 * Whether --version was requested on the command line.  It is set by
 * parse_long_option and checked in main before requiring input files.
 */
static int show_version;

/*
 * The letters of the flags column of the section table.
 *
 * Values referenced: [GABI] Figure 4-11 (Section Attribute Flags,
 * sh_flags); the letters are this command's own.
 */
static const struct flag_letter section_flag_letters[] = {
	{ELF_FILE_SHF_WRITE, 'W'},
	{ELF_FILE_SHF_ALLOC, 'A'},
	{ELF_FILE_SHF_EXECINSTR, 'X'},
	{ELF_FILE_SHF_MERGE, 'M'},
	{ELF_FILE_SHF_STRINGS, 'S'},
	{ELF_FILE_SHF_INFO_LINK, 'I'},
	{ELF_FILE_SHF_LINK_ORDER, 'L'},
	{ELF_FILE_SHF_OS_NONCONFORMING, 'O'},
	{ELF_FILE_SHF_GROUP, 'G'},
	{ELF_FILE_SHF_TLS, 'T'},
	{ELF_FILE_SHF_COMPRESSED, 'C'}
};

static void usage(void);
static int parse_options(int argc, char **argv, int *first_operand);
static int parse_long_option(const char *word);
static int parse_short_options(const char *word);
static int process_file(const char *path, int multiple);
static int read_whole_file(const char *path, unsigned char **data, size_t *size);
static int show_file(const char *path, const struct elf_file *file);
static void show_header(const struct elf_file *file);
static void show_header_line(const char *name, const char *value);
static int show_sections(const struct elf_file *file);
static int show_segments(const char *path, const struct elf_file *file);
static int show_segment_sections(const struct elf_file *file);
static int section_in_segment(const struct elf_file_section *section, const struct elf_file_segment *segment);
static int show_symbols(const char *path, const struct elf_file *file);
static int show_symbol_table(const char *path, const struct elf_file *file, size_t table);
static int show_relocations(const char *path, const struct elf_file *file);
static int show_relocation_table(const char *path, const struct elf_file *file, size_t table);
static int show_dynamic(const struct elf_file *file);
static int show_notes(const char *path, const struct elf_file *file);
static int show_note_section(const char *path, const struct elf_file *file, size_t index);
static uint32_t read_u32(const struct elf_file *file, const unsigned char *bytes);
static const char *hex_text(char *buffer, size_t size, uint64_t value, int digits);
static const char *decimal_text(char *buffer, size_t size, uint64_t value);
static const char *section_flags_text(char *buffer, size_t size, uint64_t flags);
static const char *segment_flags_text(char *buffer, uint32_t flags);
static const char *name_or_hex(char *buffer, size_t size, const char *name, uint64_t value);
static int address_digits(const struct elf_file *file);
static uint64_t section_names_number(const struct elf_file *file);
static int is_dynamic_string_tag(int64_t tag);
static int is_size_tag(int64_t tag);
static size_t find_dynamic_string_section(const struct elf_file *file);

/*
 * Runs the readelf command.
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

	/* Writes the version line and exits when --version was requested. */
	if (show_version) {
		printf("readelf (" ZEDBSD_OS_NAME ") 1.0\n");
		if (fflush(stdout) != 0 || ferror(stdout) != 0) {
			fprintf(stderr, "readelf: cannot write the standard output\n");
			return 1;
		}

		/* Succeeded: wrote the version line. */
		return 0;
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
		status = process_file(argv[index], argc - first_operand > 1);
		if (status != 0)
			failed = 1;
	}

	/* A write that failed is a failure of the command, as one of the files is. */
	if (fflush(stdout) != 0 || ferror(stdout) != 0) {
		fprintf(stderr, "readelf: cannot write the standard output\n");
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
	fprintf(stderr, "usage: readelf [-aSdhlnrsW] [--file-header] [--section-headers] [--program-headers]\n");
	fprintf(stderr, "               [--symbols] [--syms] [--dyn-syms] [--relocs] [--dynamic] [--notes]\n");
	fprintf(stderr, "               [--all] [--wide] file ...\n");
}

/*
 * Reads the options of the command line into selected_parts.
 *
 * Short options may be bundled (-hS).  The first word that is not an option,
 * or the word after "--", is the first file.  Returns 0, or 1 for an option
 * the command does not have.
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
 * Returns 0, or 1 for a word that is not an option of the command.
 */
static int
parse_long_option(
	const char *word)
{
	/* The names that select a part of the file, and the one that selects every part. */
	if (strcmp(word, "file-header") == 0) {
		selected_parts |= PART_HEADER;
	} else if (strcmp(word, "section-headers") == 0) {
		selected_parts |= PART_SECTIONS;
	} else if (strcmp(word, "program-headers") == 0) {
		selected_parts |= PART_SEGMENTS;
	} else if (strcmp(word, "symbols") == 0 || strcmp(word, "syms") == 0) {
		selected_parts |= PART_SYMBOLS;
	} else if (strcmp(word, "dyn-syms") == 0) {
		selected_parts |= PART_DYNAMIC_SYMBOLS;
	} else if (strcmp(word, "relocs") == 0) {
		selected_parts |= PART_RELOCATIONS;
	} else if (strcmp(word, "dynamic") == 0) {
		selected_parts |= PART_DYNAMIC;
	} else if (strcmp(word, "notes") == 0) {
		selected_parts |= PART_NOTES;
	} else if (strcmp(word, "all") == 0) {
		selected_parts |= PART_ALL;
	} else if (strcmp(word, "wide") == 0) {
		/* Every row is already written on one line, so the option changes nothing. */
	} else if (strcmp(word, "version") == 0) {
		show_version = 1;
	} else {
		/* Refuses a word that is no option. */
		return 1;
	}

	/* Succeeded: the option was known. */
	return 0;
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
		case 'h':
			selected_parts |= PART_HEADER;
			break;
		case 'S':
			selected_parts |= PART_SECTIONS;
			break;
		case 'l':
			selected_parts |= PART_SEGMENTS;
			break;
		case 's':
			selected_parts |= PART_SYMBOLS;
			break;
		case 'r':
			selected_parts |= PART_RELOCATIONS;
			break;
		case 'd':
			selected_parts |= PART_DYNAMIC;
			break;
		case 'n':
			selected_parts |= PART_NOTES;
			break;
		case 'a':
			selected_parts |= PART_ALL;
			break;
		case 'W':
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
 * Reads one file and writes the parts that were asked for.
 *
 * Returns 0, or 1 when the file cannot be read or is not an ELF file.
 */
static int
process_file(
	const char *path,
	int multiple)
{
	unsigned char *data;
	size_t size;
	struct elf_file file;
	int error;
	int failed;

	/* Introduces the file when more than one is written. */
	if (multiple)
		printf("\nFile: %s\n", path);

	/* Reads the whole file into memory. */
	data = NULL;
	size = 0;
	error = read_whole_file(path, &data, &size);
	if (error != 0) {
		fprintf(stderr, "readelf: %s: %s\n", path, strerror(error));

		/* Reports a file that could not be read. */
		return 1;
	}

	/* Checks the file and reads its tables. */
	error = elf_file_open(data, size, &file);
	if (error != 0) {
		fprintf(stderr, "readelf: %s: not a valid ELF file\n", path);
		free(data);

		/* Reports a file that is not ELF or is damaged. */
		return 1;
	}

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
 * Returns 0, or 1 when a table of the file was damaged.
 */
static int
show_file(
	const char *path,
	const struct elf_file *file)
{
	int failed;
	int status;

	failed = 0;

	/* Writes the file header. */
	if ((selected_parts & PART_HEADER) != 0)
		show_header(file);

	/* Writes the section table. */
	if ((selected_parts & PART_SECTIONS) != 0) {
		status = show_sections(file);
		if (status != 0)
			failed = 1;
	}

	/* Writes the program header table. */
	if ((selected_parts & PART_SEGMENTS) != 0) {
		status = show_segments(path, file);
		if (status != 0)
			failed = 1;
	}

	/* Writes the symbol tables. */
	if ((selected_parts & (PART_SYMBOLS | PART_DYNAMIC_SYMBOLS)) != 0) {
		status = show_symbols(path, file);
		if (status != 0)
			failed = 1;
	}

	/* Writes the relocation tables. */
	if ((selected_parts & PART_RELOCATIONS) != 0) {
		status = show_relocations(path, file);
		if (status != 0)
			failed = 1;
	}

	/* Writes the dynamic array. */
	if ((selected_parts & PART_DYNAMIC) != 0) {
		status = show_dynamic(file);
		if (status != 0)
			failed = 1;
	}

	/* Writes the notes. */
	if ((selected_parts & PART_NOTES) != 0) {
		status = show_notes(path, file);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether a table was damaged. */
	return failed;
}

/* Writes the ELF header as a list of "name: value" lines. */
static void
show_header(
	const struct elf_file *file)
{
	char text[96];
	char number[32];
	const char *name;

	printf("ELF Header:\n");

	/* The class tells the width of every address in the file. */
	if (file->is64)
		show_header_line("Class:", "ELF64");
	else
		show_header_line("Class:", "ELF32");

	/* The byte order of every multi-byte field. */
	if (file->big_endian)
		show_header_line("Data:", "big-endian");
	else
		show_header_line("Data:", "little-endian");

	/* The operating system ABI, as the number the file holds. */
	show_header_line("OS ABI:", decimal_text(number, sizeof(number), file->header.osabi));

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
	show_header_line("Type:", name_or_hex(text, sizeof(text), name, file->header.type));

	/* The machine the code is for. */
	name = readelf_name_machine(file->header.machine);
	show_header_line("Machine:", name_or_hex(text, sizeof(text), name, file->header.machine));

	/* The version of the file format. */
	show_header_line("Version:", decimal_text(number, sizeof(number), file->header.version));

	/* The address where the program starts. */
	show_header_line("Entry point address:", hex_text(text, sizeof(text), file->header.entry, 1));

	/* Where the program header table is and how large it is. */
	snprintf(text, sizeof(text), "offset 0x%llx, %lu entries of %u bytes",
		 (unsigned long long)file->header.phoff,
		 (unsigned long)file->segment_count,
		 (unsigned)file->header.phentsize);
	show_header_line("Program headers:", text);

	/* Where the section header table is and how large it is. */
	snprintf(text, sizeof(text), "offset 0x%llx, %lu entries of %u bytes",
		 (unsigned long long)file->header.shoff,
		 (unsigned long)file->section_count,
		 (unsigned)file->header.shentsize);
	show_header_line("Section headers:", text);

	/* The processor-specific flags of the file. */
	show_header_line("Flags:", hex_text(text, sizeof(text), file->header.flags, 1));

	/* The size of this header. */
	show_header_line("Header size:", decimal_text(number, sizeof(number), file->header.ehsize));

	/* The index of the section that holds the section names. */
	show_header_line("Section name table:", decimal_text(number, sizeof(number), section_names_number(file)));
}

/* Writes one line of the file header: the name padded to its column, then the value. */
static void
show_header_line(
	const char *name,
	const char *value)
{
	printf("  %-*s%s\n", HEADER_NAME_WIDTH, name, value);
}

/*
 * Writes the section table, one section to a line.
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
	char number[24];
	char address[32];
	char offset[32];
	char size[32];
	char entsize[32];
	char type_text[32];
	char flags[40];
	char link[24];
	char info[24];
	char align[24];
	const char *type_name;

	digits = address_digits(file);

	/* Writes the heading and the names of the columns. */
	printf("Sections:\n");
	printf("%-4s%-20s %-14s %-*s %-10s %-10s %-10s %-6s %-5s %-5s %s\n",
	       "Nr", "Name", "Type", digits + 2, "Address", "Offset", "Size",
	       "EntSize", "Flags", "Link", "Info", "Align");

	/* Writes one row for each section. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		section = &file->sections[index];

		type_name = readelf_name_section_type(section->type);
		printf("%-4s%-20s %-14s %-*s %-10s %-10s %-10s %-6s %-5s %-5s %s\n",
		       decimal_text(number, sizeof(number), index),
		       elf_file_section_name(file, index),
		       name_or_hex(type_text, sizeof(type_text), type_name, section->type),
		       digits + 2, hex_text(address, sizeof(address), section->addr, digits),
		       hex_text(offset, sizeof(offset), section->offset, 8),
		       hex_text(size, sizeof(size), section->size, 8),
		       hex_text(entsize, sizeof(entsize), section->entsize, 8),
		       section_flags_text(flags, sizeof(flags), section->flags),
		       decimal_text(link, sizeof(link), section->link),
		       decimal_text(info, sizeof(info), section->info),
		       decimal_text(align, sizeof(align), section->addralign));
	}

	/* Succeeded: the table was written. */
	return 0;
}

/*
 * Writes the program header table, the interpreter, and the sections each
 * segment holds.
 *
 * Returns 0, or 1 when the interpreter path is not terminated.
 */
static int
show_segments(
	const char *path,
	const struct elf_file *file)
{
	size_t index;
	const struct elf_file_segment *segment;
	int digits;
	int failed;
	char type_text[32];
	char offset[32];
	char vaddr[32];
	char paddr[32];
	char filesz[32];
	char memsz[32];
	char flags[8];
	char align[32];
	const char *type_name;
	const unsigned char *interpreter;
	int status;

	failed = 0;
	digits = address_digits(file);

	/* Writes the heading and the names of the columns. */
	printf("Segments:\n");
	printf("%-10s %-10s %-*s %-*s %-10s %-10s %-5s %s\n",
	       "Type", "Offset", digits + 2, "VirtAddr", digits + 2, "PhysAddr",
	       "FileSize", "MemSize", "Flags", "Align");

	/* Writes one row for each segment. */
	for (index = 0;
	     index < file->segment_count;
	     index++) {
		segment = &file->segments[index];

		type_name = readelf_name_segment_type(segment->type);
		printf("%-10s %-10s %-*s %-*s %-10s %-10s %-5s %s\n",
		       name_or_hex(type_text, sizeof(type_text), type_name, segment->type),
		       hex_text(offset, sizeof(offset), segment->offset, 8),
		       digits + 2, hex_text(vaddr, sizeof(vaddr), segment->vaddr, digits),
		       digits + 2, hex_text(paddr, sizeof(paddr), segment->paddr, digits),
		       hex_text(filesz, sizeof(filesz), segment->filesz, 8),
		       hex_text(memsz, sizeof(memsz), segment->memsz, 8),
		       segment_flags_text(flags, segment->flags),
		       hex_text(align, sizeof(align), segment->align, 1));

		/* The interpreter's path follows the row that names it. */
		if (segment->type == ELF_FILE_PT_INTERP) {
			interpreter = file->data + segment->offset;
			if (memchr(interpreter, '\0', (size_t)segment->filesz) != NULL) {
				printf("    interpreter: %s\n", (const char *)interpreter);
			} else {
				fprintf(stderr, "readelf: %s: interpreter path of segment %lu is not terminated\n",
					path, (unsigned long)index);
				failed = 1;
			}
		}
	}

	/* Writes which sections each segment holds. */
	status = show_segment_sections(file);
	if (status != 0)
		failed = 1;

	/* Reports whether the interpreter path was damaged. */
	return failed;
}

/*
 * Writes, for each segment, the names of the sections that lie inside it.
 *
 * Returns 0.
 */
static int
show_segment_sections(
	const struct elf_file *file)
{
	size_t segment_index;
	size_t section_index;

	printf("Segment sections:\n");

	/* Writes one line for each segment. */
	for (segment_index = 0;
	     segment_index < file->segment_count;
	     segment_index++) {
		printf("  %02lu:", (unsigned long)segment_index);

		/* Adds each section that lies inside the segment. */
		for (section_index = 0;
		     section_index < file->section_count;
		     section_index++) {
			if (section_in_segment(&file->sections[section_index],
					       &file->segments[segment_index]))
				printf(" %s", elf_file_section_name(file, section_index));
		}
		printf("\n");
	}

	/* Succeeded: every segment was written. */
	return 0;
}

/*
 * Tells whether a section lies inside a segment.
 *
 * A section lies inside when it occupies memory and its whole range is in the
 * memory range of the segment.  A thread-local section belongs to the
 * thread-local segment only, and the uninitialized thread-local section takes
 * no address space, so no other segment holds it.
 */
static int
section_in_segment(
	const struct elf_file_section *section,
	const struct elf_file_segment *segment)
{
	/* Only a segment that describes memory of the file holds sections. */
	if (segment->type != ELF_FILE_PT_LOAD &&
	    segment->type != ELF_FILE_PT_DYNAMIC &&
	    segment->type != ELF_FILE_PT_INTERP &&
	    segment->type != ELF_FILE_PT_NOTE &&
	    segment->type != ELF_FILE_PT_TLS)
		return 0;

	/* A section that is not loaded is in no segment. */
	if ((section->flags & ELF_FILE_SHF_ALLOC) == 0)
		return 0;

	/* A segment without memory holds nothing. */
	if (segment->memsz == 0)
		return 0;

	/* Only the thread-local segment holds thread-local sections. */
	if (segment->type == ELF_FILE_PT_TLS) {
		if ((section->flags & ELF_FILE_SHF_TLS) == 0)
			return 0;
	} else if ((section->flags & ELF_FILE_SHF_TLS) != 0 &&
		   section->type == ELF_FILE_SHT_NOBITS) {
		return 0;
	}

	/* The section must begin inside the segment. */
	if (section->addr < segment->vaddr)
		return 0;

	/* The section must end inside the segment. */
	if (section->size > segment->memsz)
		return 0;

	if (section->addr - segment->vaddr > segment->memsz - section->size)
		return 0;

	/* The whole range of the section is inside the segment. */
	return 1;
}

/*
 * Writes every symbol table the options ask for.
 *
 * Returns 0, or 1 when a table has an entry that cannot be read.
 */
static int
show_symbols(
	const char *path,
	const struct elf_file *file)
{
	size_t index;
	int failed;
	int wanted;
	int status;

	failed = 0;

	/* Writes each symbol table the options ask for. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		wanted = 0;
		if (file->sections[index].type == ELF_FILE_SHT_SYMTAB &&
		    (selected_parts & PART_SYMBOLS) != 0)
			wanted = 1;
		if (file->sections[index].type == ELF_FILE_SHT_DYNSYM &&
		    (selected_parts & (PART_SYMBOLS | PART_DYNAMIC_SYMBOLS)) != 0)
			wanted = 1;

		if (!wanted)
			continue;

		status = show_symbol_table(path, file, index);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether a table was damaged. */
	return failed;
}

/*
 * Writes one symbol table, one symbol to a line.
 *
 * Returns 0, or 1 when an entry cannot be read; the rest of the table is
 * then left out.
 */
static int
show_symbol_table(
	const char *path,
	const struct elf_file *file,
	size_t table)
{
	size_t count;
	size_t index;
	struct elf_file_symbol symbol;
	int digits;
	int error;
	char number[32];
	char value[32];
	char size[32];
	char type_text[32];
	char bind_text[32];
	char visibility_text[32];
	char section_text[32];
	const char *type_name;
	const char *bind_name;
	const char *visibility_name;
	const char *name;

	digits = address_digits(file);
	count = elf_file_entry_count(file, table);

	/* Writes the heading and the names of the columns. */
	printf("Symbols in '%s' (%lu):\n", elf_file_section_name(file, table), (unsigned long)count);
	printf("%-6s %-*s %-8s %-8s %-7s %-10s %-7s %s\n",
	       "Num", digits + 2, "Value", "Size", "Type", "Bind", "Visibility",
	       "Section", "Name");

	/* Writes one row for each symbol. */
	for (index = 0;
	     index < count;
	     index++) {
		error = elf_file_symbol(file, table, index, &symbol);
		if (error != 0) {
			fprintf(stderr, "readelf: %s: damaged symbol %lu of '%s'\n", path,
				(unsigned long)index, elf_file_section_name(file, table));

			/* Reports a symbol that cannot be read. */
			return 1;
		}

		/* Names the section the symbol is in, or the special value it holds. */
		if (symbol.shndx == ELF_FILE_SHN_UNDEF)
			snprintf(section_text, sizeof(section_text), "UND");
		else if (symbol.shndx < file->section_count)
			snprintf(section_text, sizeof(section_text), "%lu", (unsigned long)symbol.shndx);
		else if (symbol.shndx == ELF_FILE_SHN_ABS)
			snprintf(section_text, sizeof(section_text), "ABS");
		else if (symbol.shndx == ELF_FILE_SHN_COMMON)
			snprintf(section_text, sizeof(section_text), "COM");
		else if (symbol.shndx >= ELF_FILE_SHN_LORESERVE)
			snprintf(section_text, sizeof(section_text), "0x%x", (unsigned)symbol.shndx);
		else
			snprintf(section_text, sizeof(section_text), "%u", (unsigned)symbol.shndx);

		/* A section symbol has no name of its own, so it is named by its section. */
		if (symbol.type == ELF_FILE_STT_SECTION && symbol.shndx < file->section_count) {
			name = elf_file_section_name(file, symbol.shndx);
		} else {
			/* Reads the name from the string table the table links to. */
			name = elf_file_string(file, file->sections[table].link, symbol.name);
			if (name == NULL)
				name = "<invalid>";
		}

		snprintf(number, sizeof(number), "%lu:", (unsigned long)index);
		type_name = readelf_name_symbol_type(symbol.type);
		bind_name = readelf_name_symbol_bind(symbol.bind);
		visibility_name = readelf_name_visibility(symbol.visibility);
		printf("%-6s %-*s %-8s %-8s %-7s %-10s %-7s %s\n",
		       number,
		       digits + 2, hex_text(value, sizeof(value), symbol.value, digits),
		       decimal_text(size, sizeof(size), symbol.size),
		       name_or_hex(type_text, sizeof(type_text), type_name, symbol.type),
		       name_or_hex(bind_text, sizeof(bind_text), bind_name, symbol.bind),
		       name_or_hex(visibility_text, sizeof(visibility_text), visibility_name, symbol.visibility),
		       section_text,
		       name);
	}

	/* Succeeded: the table was written. */
	return 0;
}

/*
 * Writes every relocation table of the file.
 *
 * Returns 0, or 1 when a table has an entry that cannot be read.
 */
static int
show_relocations(
	const char *path,
	const struct elf_file *file)
{
	size_t index;
	int failed;
	int status;

	failed = 0;

	/* Writes each relocation table. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		if (file->sections[index].type != ELF_FILE_SHT_REL &&
		    file->sections[index].type != ELF_FILE_SHT_RELA)
			continue;

		status = show_relocation_table(path, file, index);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether a table was damaged. */
	return failed;
}

/*
 * Writes one relocation table, one entry to a line.
 *
 * Returns 0, or 1 when an entry cannot be read; the rest of the table is
 * then left out.
 */
static int
show_relocation_table(
	const char *path,
	const struct elf_file *file,
	size_t table)
{
	size_t count;
	size_t index;
	size_t symbol_table;
	struct elf_file_relocation relocation;
	struct elf_file_symbol symbol;
	int digits;
	int error;
	char offset[32];
	char type_text[40];
	char addend[32];
	char heading[32];
	const char *type_name;
	const char *name;
	const char *addend_text;

	digits = address_digits(file);
	count = elf_file_entry_count(file, table);
	symbol_table = file->sections[table].link;

	/* Writes the heading and the names of the columns. */
	hex_text(heading, sizeof(heading), file->sections[table].offset, 1);
	printf("Relocations in '%s' (%lu, offset %s):\n", elf_file_section_name(file, table),
	       (unsigned long)count, heading);
	printf("%-*s %-26s %-24s %s\n", digits + 2, "Offset", "Type", "Symbol", "Addend");

	/* Writes one row for each relocation. */
	for (index = 0;
	     index < count;
	     index++) {
		error = elf_file_relocation(file, table, index, &relocation);
		if (error != 0) {
			fprintf(stderr, "readelf: %s: damaged relocation %lu of '%s'\n", path,
				(unsigned long)index, elf_file_section_name(file, table));

			/* Reports a relocation that cannot be read. */
			return 1;
		}

		/* Names the symbol the relocation refers to; symbol 0 is no symbol. */
		name = "";
		if (relocation.symbol != 0) {
			error = elf_file_symbol(file, symbol_table, relocation.symbol, &symbol);
			if (error != 0) {
				name = "<invalid>";
			} else if (symbol.type == ELF_FILE_STT_SECTION) {
				/* A section symbol is named by the section it stands for. */
				name = elf_file_section_name(file, symbol.shndx);
			} else {
				name = elf_file_string(file, file->sections[symbol_table].link, symbol.name);
				if (name == NULL)
					name = "<invalid>";
			}
		}

		/* The addend is a signed decimal, or a dash for a table that has none. */
		if (relocation.has_addend) {
			snprintf(addend, sizeof(addend), "%lld", (long long)relocation.addend);
			addend_text = addend;
		} else {
			addend_text = "-";
		}

		type_name = readelf_name_relocation(file->header.machine, relocation.type);
		printf("%-*s %-26s %-24s %s\n",
		       digits + 2, hex_text(offset, sizeof(offset), relocation.offset, digits),
		       name_or_hex(type_text, sizeof(type_text), type_name, relocation.type),
		       name,
		       addend_text);
	}

	/* Succeeded: the table was written. */
	return 0;
}

/*
 * Writes the dynamic array, one entry to a line.
 *
 * Returns 0, or 1 when an entry cannot be read.
 */
static int
show_dynamic(
	const struct elf_file *file)
{
	size_t count;
	size_t index;
	size_t string_section;
	int64_t tag;
	uint64_t value;
	int error;
	char tag_text[40];
	char value_text[40];
	const char *tag_name;
	const char *string;

	count = elf_file_dynamic_count(file);

	/* A file without a dynamic array has nothing to write. */
	if (count == 0)
		return 0;

	string_section = find_dynamic_string_section(file);

	/* Writes the heading and the names of the columns. */
	printf("Dynamic (%lu):\n", (unsigned long)count);
	printf("%-16s %s\n", "Tag", "Value");

	/* Writes one row for each entry. */
	for (index = 0;
	     index < count;
	     index++) {
		error = elf_file_dynamic(file, index, &tag, &value);
		if (error != 0) {
			/* Reports an entry that cannot be read. */
			return 1;
		}

		tag_name = readelf_name_dynamic_tag(tag);
		if (tag_name != NULL)
			snprintf(tag_text, sizeof(tag_text), "%s", tag_name);
		else
			snprintf(tag_text, sizeof(tag_text), "0x%llx", (unsigned long long)tag);

		/* A library name or search path is written as the string it points to. */
		string = NULL;
		if (is_dynamic_string_tag(tag) && string_section != NO_SECTION)
			string = elf_file_string(file, string_section, value);

		if (string != NULL)
			printf("%-16s %s\n", tag_text, string);
		else if (is_size_tag(tag))
			printf("%-16s %s\n", tag_text, decimal_text(value_text, sizeof(value_text), value));
		else
			printf("%-16s %s\n", tag_text, hex_text(value_text, sizeof(value_text), value, 1));
	}

	/* Succeeded: the array was written. */
	return 0;
}

/*
 * Writes the notes of every note section.
 *
 * Returns 0, or 1 when a note section is cut short.
 */
static int
show_notes(
	const char *path,
	const struct elf_file *file)
{
	size_t index;
	int failed;
	int status;

	failed = 0;

	/* Writes each note section. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		if (file->sections[index].type != ELF_FILE_SHT_NOTE)
			continue;

		status = show_note_section(path, file, index);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether a note section was damaged. */
	return failed;
}

/*
 * Writes the notes of one note section: the owner, the type and the size of
 * each.
 *
 * A note is a header of three 32-bit words (name size, description size,
 * type), the name and the description, each padded to four bytes.  Returns
 * 0, or 1 when a note runs past the end of the section.
 */
static int
show_note_section(
	const char *path,
	const struct elf_file *file,
	size_t index)
{
	const unsigned char *bytes;
	uint64_t size;
	uint64_t position;
	uint64_t name_size;
	uint64_t description_size;
	uint32_t type;
	uint64_t padded_name;
	uint64_t padded_description;
	const unsigned char *end_of_name;
	size_t name_length;

	bytes = file->data + file->sections[index].offset;
	size = file->sections[index].size;

	printf("Notes in '%s':\n", elf_file_section_name(file, index));

	/* Writes one line for each note. */
	position = 0;
	while (size - position >= 12) {
		name_size = read_u32(file, bytes + position);
		description_size = read_u32(file, bytes + position + 4);
		type = read_u32(file, bytes + position + 8);
		position += 12;

		/* Both parts are padded to four bytes, and must lie inside the section. */
		padded_name = (name_size + 3) & ~(uint64_t)3;
		padded_description = (description_size + 3) & ~(uint64_t)3;
		if (padded_name > size - position)
			break;

		if (padded_description > size - position - padded_name)
			break;

		/* The owner is the name without its terminating zero. */
		name_length = (size_t)name_size;
		end_of_name = memchr(bytes + position, '\0', name_length);
		if (end_of_name != NULL)
			name_length = (size_t)(end_of_name - (bytes + position));

		printf("  owner=%.*s type=%lu size=%lu\n", (int)name_length,
		       (const char *)(bytes + position), (unsigned long)type,
		       (unsigned long)description_size);

		position += padded_name + padded_description;
	}

	/* Reports a note that is cut short. */
	if (position != size) {
		fprintf(stderr, "readelf: %s: damaged note in '%s'\n", path,
			elf_file_section_name(file, index));
		return 1;
	}

	/* Succeeded: every note was written. */
	return 0;
}

/* Reads a 32-bit word in the byte order of the file. */
static uint32_t
read_u32(
	const struct elf_file *file,
	const unsigned char *bytes)
{
	uint32_t value;

	/* Joins the four bytes in the byte order the file uses. */
	if (file->big_endian) {
		value = (uint32_t)bytes[0] << 24;
		value |= (uint32_t)bytes[1] << 16;
		value |= (uint32_t)bytes[2] << 8;
		value |= (uint32_t)bytes[3];
	} else {
		value = (uint32_t)bytes[3] << 24;
		value |= (uint32_t)bytes[2] << 16;
		value |= (uint32_t)bytes[1] << 8;
		value |= (uint32_t)bytes[0];
	}

	/* Reports the word. */
	return value;
}

/*
 * Formats a number as "0x" and lower-case hexadecimal digits, at least
 * the given number of digits wide, and returns the buffer.
 */
static const char *
hex_text(
	char *buffer,
	size_t size,
	uint64_t value,
	int digits)
{
	/* Writes the digits into the caller's buffer. */
	snprintf(buffer, size, "0x%0*llx", digits, (unsigned long long)value);

	/* Reports the text. */
	return buffer;
}

/* Formats a number in decimal and returns the buffer. */
static const char *
decimal_text(
	char *buffer,
	size_t size,
	uint64_t value)
{
	/* Writes the digits into the caller's buffer. */
	snprintf(buffer, size, "%llu", (unsigned long long)value);

	/* Reports the text. */
	return buffer;
}

/*
 * Formats the flags of a section as letters and returns the buffer.
 *
 * A bit that has no letter is written as "x".
 */
static const char *
section_flags_text(
	char *buffer,
	size_t size,
	uint64_t flags)
{
	size_t index;
	size_t length;
	uint64_t known;

	length = 0;
	known = 0;

	/* Adds the letter of each flag that is set. */
	for (index = 0;
	     index < sizeof(section_flag_letters) / sizeof(section_flag_letters[0]);
	     index++) {
		known |= section_flag_letters[index].bit;
		if ((flags & section_flag_letters[index].bit) != 0 && length + 1 < size) {
			buffer[length] = section_flag_letters[index].letter;
			length++;
		}
	}

	/* Marks bits that have no letter. */
	if ((flags & ~known) != 0 && length + 1 < size) {
		buffer[length] = 'x';
		length++;
	}

	buffer[length] = '\0';

	/* Reports the text. */
	return buffer;
}

/*
 * Formats the permission bits of a segment as three characters, "R", "W" and
 * "E" in place or a dash, and returns the buffer (at least 4 bytes).
 */
static const char *
segment_flags_text(
	char *buffer,
	uint32_t flags)
{
	/* Each permission has its own place in the text. */
	buffer[0] = (flags & ELF_FILE_PF_R) != 0 ? 'R' : '-';
	buffer[1] = (flags & ELF_FILE_PF_W) != 0 ? 'W' : '-';
	buffer[2] = (flags & ELF_FILE_PF_X) != 0 ? 'E' : '-';
	buffer[3] = '\0';

	/* Reports the text. */
	return buffer;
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
	hex_text(buffer, size, value, 1);

	/* Reports the text. */
	return buffer;
}

/*
 * Returns the number of the section that holds the section names: e_shstrndx,
 * or the sh_link of section 0 when e_shstrndx is SHN_XINDEX.
 */
static uint64_t
section_names_number(
	const struct elf_file *file)
{
	/* An ordinary number is the one the header holds. */
	if (file->header.shstrndx != ELF_FILE_SHN_XINDEX || file->section_count == 0) {
		/* Reports the number of the header. */
		return file->header.shstrndx;
	}

	/* The escape value is resolved by section 0. */
	return file->sections[0].link;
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

/* Tells whether the value of a dynamic tag is an offset into the string table. */
static int
is_dynamic_string_tag(
	int64_t tag)
{
	/* The tags that name a library or a search path. */
	if (tag == ELF_FILE_DT_NEEDED)
		return 1;

	if (tag == ELF_FILE_DT_SONAME)
		return 1;

	if (tag == ELF_FILE_DT_RPATH)
		return 1;

	if (tag == ELF_FILE_DT_RUNPATH)
		return 1;

	/* Every other tag holds a number or an address. */
	return 0;
}

/* Tells whether the value of a dynamic tag is a size or a count, written in decimal. */
static int
is_size_tag(
	int64_t tag)
{
	/* The tags that hold a size in bytes. */
	switch (tag) {
	case ELF_FILE_DT_PLTRELSZ:
	case ELF_FILE_DT_RELASZ:
	case ELF_FILE_DT_RELAENT:
	case ELF_FILE_DT_STRSZ:
	case ELF_FILE_DT_SYMENT:
	case ELF_FILE_DT_RELSZ:
	case ELF_FILE_DT_RELENT:
	case ELF_FILE_DT_INIT_ARRAYSZ:
	case ELF_FILE_DT_FINI_ARRAYSZ:
	case ELF_FILE_DT_PREINIT_ARRAYSZ:
		return 1;
	default:
		return 0;
	}
}

/*
 * Finds the string table the dynamic array names its strings in: the table
 * the dynamic section links to.
 *
 * Returns the index of the string table section, or NO_SECTION when the file
 * has no dynamic section.
 */
static size_t
find_dynamic_string_section(
	const struct elf_file *file)
{
	size_t index;

	/* Looks for the dynamic section. */
	for (index = 0;
	     index < file->section_count;
	     index++) {
		if (file->sections[index].type == ELF_FILE_SHT_DYNAMIC)
			return file->sections[index].link;
	}

	/* The file has no dynamic section. */
	return NO_SECTION;
}
