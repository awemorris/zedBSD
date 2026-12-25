/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rvcscan tool: looks in riscv64 ELF files and archives for compressed
 * instructions, and for other things a CPU without them cannot run.  It is
 * written apart from the tools' own ELF reader and includes none of their
 * headers, so that it checks their output against a second reading.
 *
 * Usage: rvcscan [--linked] [--allow-fp] [--list-data] FILE...
 *
 * Each FILE is a riscv64 ELF file or an archive (every ELF member is read, any
 * other member is skipped).  In each file, the PROGBITS sections that are
 * executable are read by their mapping symbols: $x (and a name that begins
 * with $x) starts instructions, $d starts data, and a section without a
 * mapping symbol is all instructions.  A file fails when the e_flags have the
 * RVC bit, when instructions hold two bytes whose low two bits are not 11 (a
 * compressed instruction), when an instruction or a region of instructions or
 * of data does not begin on a multiple of four, when a region does not end on
 * one, or when it holds a fused multiply-add or a square root (--allow-fp only
 * counts those).  A file without a .symtab cannot be judged.  --linked is for
 * a linked file, where the linker fills the gaps between input sections with
 * zero bytes: a run of zeros that reaches the next symbol or the end of the
 * section is padding, not a failure.
 *
 * The bytes of a data region are not looked into: compressed instructions
 * written as data (for example two .half directives) are not found.
 * --list-data writes the place and size of each data region, for a person to
 * check.
 *
 * The exit status is 0 when every file passes, 1 when one fails, and 2 when a
 * file cannot be judged or read, no ELF file was read, or the command line is
 * wrong (1 wins over 2).
 * The files are untrusted: every offset and size is checked.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* The exit status of a run whose files all pass. */
#define RS_EXIT_PASS 0

/* The exit status of a run with a failing file. */
#define RS_EXIT_FAIL 1

/* The exit status of a run with a file that cannot be judged or read, or a bad command line. */
#define RS_EXIT_UNKNOWN 2

/* The size in bytes of the ELF64 header (Elf64_Ehdr). */
#define RS_HEADER_SIZE 64

/* The size in bytes of one ELF64 section header (Elf64_Shdr). */
#define RS_SECTION_SIZE 64

/* The size in bytes of one ELF64 symbol (Elf64_Sym). */
#define RS_SYMBOL_SIZE 24

/* The largest file the tool reads, so a hostile size cannot exhaust memory. */
#define RS_MAX_FILE_SIZE 0x40000000UL

/* The failures of one ELF file that are written out; the others are only counted. */
#define RS_LINES_PER_FILE 5

/* The class byte of a 64-bit file (ELFCLASS64). */
#define RS_ELFCLASS64 2

/* The data encoding byte of a file with the least significant byte first (ELFDATA2LSB). */
#define RS_ELFDATA2LSB 1

/* The object file type of a relocatable file (ET_REL). */
#define RS_ET_REL 1

/* The object file type of an executable (ET_EXEC). */
#define RS_ET_EXEC 2

/* The object file type of a shared object (ET_DYN). */
#define RS_ET_DYN 3

/* The machine number of RISC-V (EM_RISCV). */
#define RS_EM_RISCV 243

/* The e_flags bit of an object whose code holds compressed instructions (EF_RISCV_RVC). */
#define RS_EF_RISCV_RVC 0x1U

/* The section type of a section with contents (SHT_PROGBITS). */
#define RS_SHT_PROGBITS 1

/* The section type of the symbol table (SHT_SYMTAB). */
#define RS_SHT_SYMTAB 2

/* The section type of the extended section index table (SHT_SYMTAB_SHNDX). */
#define RS_SHT_SYMTAB_SHNDX 18

/* The section flag of a section that holds instructions (SHF_EXECINSTR). */
#define RS_SHF_EXECINSTR 0x4U

/* The first reserved section header index (SHN_LORESERVE). */
#define RS_SHN_LORESERVE 0xff00U

/* The section header index that says the real index is in the extended table (SHN_XINDEX). */
#define RS_SHN_XINDEX 0xffffU

/* The kinds of a symbol: any other, the start of instructions ($x) and the start of data ($d). */
#define RS_KIND_OTHER 0
#define RS_KIND_CODE 1
#define RS_KIND_DATA 2

/*
 * What one run was asked to do; it lives for the whole run.
 */
struct rs_options {
	int linked;		/* --linked: zero padding of the linker is not a failure */
	int allow_fp;		/* --allow-fp: fused multiply-add and square root are only counted */
	int list_data;		/* --list-data: each data region of the code is written out */
};

/*
 * What the files of a run held, added up for the summary.
 */
struct rs_totals {
	unsigned long files;		/* the ELF files read */
	unsigned long instructions;	/* the four-byte instructions */
	unsigned long data_regions;	/* the $d regions of the executable sections */
	unsigned long data_bytes;	/* the bytes in them */
	unsigned long padding_bytes;	/* the bytes of linker padding (--linked) */
	unsigned long compressed;	/* compressed instructions, and e_flags with the RVC bit */
	unsigned long fp;		/* fused multiply-add and square root instructions */
	unsigned long misplaced;	/* regions that hold an instruction or data off a multiple of four */
	unsigned long no_symtab;	/* files without a .symtab */
	unsigned long unreadable;	/* files that could not be read */
};

/*
 * One ELF file being read: its bytes, its name in the messages, and the
 * header fields the sections need.
 */
struct rs_file {
	const unsigned char *bytes;
	uint64_t size;
	const char *name;		/* the operand */
	const char *member;		/* the archive member, or NULL */
	uint64_t section_offset;	/* e_shoff */
	uint64_t section_count;
	uint64_t names_index;		/* the section of the section names */
	unsigned type;			/* e_type */
	unsigned long reported;		/* failures of this file, written out or not */
};

/*
 * One section header.
 */
struct rs_section {
	uint32_t name;
	uint32_t type;
	uint64_t flags;
	uint64_t address;
	uint64_t offset;
	uint64_t size;
	uint32_t link;
	uint64_t entry_size;
};

/*
 * One symbol that lies in a section: the offset in it, what it marks, and its
 * place in the symbol table, which keeps symbols at one offset in order.
 */
struct rs_symbol {
	uint32_t section;
	uint64_t offset;
	int kind;		/* RS_KIND_* */
	uint64_t index;
};

static int rs_scan_operand(const struct rs_options *options, struct rs_totals *totals, const char *path);
static unsigned char *rs_read_file(const char *path, uint64_t *size);
static int rs_scan_archive(const struct rs_options *options, struct rs_totals *totals, const char *path, const unsigned char *bytes, uint64_t size);
static int rs_member_name(const unsigned char *header, const unsigned char *names, uint64_t names_size, const unsigned char **data, uint64_t *data_size, char *name, size_t capacity);
static int rs_decimal(const unsigned char *field, size_t length, uint64_t *value);
static int rs_scan_elf(const struct rs_options *options, struct rs_totals *totals, struct rs_file *file);
static int rs_read_header(struct rs_file *file);
static int rs_read_section(const struct rs_file *file, uint64_t index, struct rs_section *section);
static int rs_load_symbols(const struct rs_file *file, uint64_t table_index, struct rs_symbol **symbols, uint64_t *count);
static int rs_compare_symbols(const void *left, const void *right);
static void rs_scan_section(const struct rs_options *options, struct rs_totals *totals, struct rs_file *file, const struct rs_section *section, const char *section_name, const struct rs_symbol *symbols, uint64_t count);
static void rs_scan_code(const struct rs_options *options, struct rs_totals *totals, struct rs_file *file, const struct rs_section *section, const char *section_name, const struct rs_symbol *symbols, uint64_t count, uint64_t from, uint64_t start, uint64_t end);
static void rs_scan_data(const struct rs_options *options, struct rs_totals *totals, struct rs_file *file, const struct rs_section *section, const char *section_name, uint64_t start, uint64_t end);
static void rs_report(struct rs_file *file, const char *section_name, uint64_t offset, const char *reason);
static void rs_print_name(FILE *stream, const struct rs_file *file);
static const char *rs_section_name(const struct rs_file *file, const struct rs_section *section);
static int rs_fits(uint64_t offset, uint64_t length, uint64_t size);
static unsigned rs_get16(const unsigned char *bytes);
static uint32_t rs_get32(const unsigned char *bytes);
static uint64_t rs_get64(const unsigned char *bytes);

/*
 * Scans the files of the command line and writes the summary.
 */
int
main(
	int argc,
	char **argv)
{
	struct rs_options options;
	struct rs_totals totals;
	unsigned long failures;
	int index;
	int first;
	int different;
	int status;

	/* Reads the options, which come before the files. */
	memset(&options, 0, sizeof(options));
	memset(&totals, 0, sizeof(totals));
	for (first = 1; first < argc; first++) {
		different = strcmp(argv[first], "--linked");
		if (different == 0) {
			options.linked = 1;
			continue;
		}
		different = strcmp(argv[first], "--allow-fp");
		if (different == 0) {
			options.allow_fp = 1;
			continue;
		}
		different = strcmp(argv[first], "--list-data");
		if (different == 0) {
			options.list_data = 1;
			continue;
		}
		break;
	}

	/* A command line without a file, or with another option, is wrong. */
	if (first >= argc || argv[first][0] == '-') {
		fprintf(stderr, "usage: rvcscan [--linked] [--allow-fp] [--list-data] FILE...\n");
		return RS_EXIT_UNKNOWN;
	}

	/* Scans each file; one that cannot be read is counted and the others go on. */
	for (index = first; index < argc; index++) {
		status = rs_scan_operand(&options, &totals, argv[index]);
		if (status != 0)
			totals.unreadable++;
	}

	/* The data found in code is reported, whatever the verdict. */
	printf("rvcscan: %lu data regions in code, %lu bytes\n", totals.data_regions, totals.data_bytes);

	/* A failure wins over a file that cannot be judged. */
	failures = totals.compressed + totals.misplaced;
	if (options.allow_fp == 0)
		failures += totals.fp;
	if (failures != 0) {
		printf("rvcscan: FAIL (%lu files, %lu compressed, %lu fp, %lu misplaced)\n", totals.files, totals.compressed, totals.fp, totals.misplaced);
		return RS_EXIT_FAIL;
	}

	/* A file without a symbol table has no mapping symbols to judge by. */
	if (totals.no_symtab != 0) {
		printf("rvcscan: UNKNOWN (%lu files without a symbol table)\n", totals.no_symtab);
		return RS_EXIT_UNKNOWN;
	}

	/* A file that could not be read is not passed. */
	if (totals.unreadable != 0) {
		printf("rvcscan: UNKNOWN (%lu files could not be read)\n", totals.unreadable);
		return RS_EXIT_UNKNOWN;
	}

	/* A run that read no ELF file has checked nothing, as with an empty archive. */
	if (totals.files == 0) {
		printf("rvcscan: UNKNOWN (no ELF files)\n");
		return RS_EXIT_UNKNOWN;
	}

	/* Succeeded: every file passed. */
	printf("rvcscan: PASS (%lu files, %lu instructions, %lu data bytes, %lu padding bytes)\n", totals.files, totals.instructions, totals.data_bytes, totals.padding_bytes);
	return RS_EXIT_PASS;
}

/* Scans one operand, an ELF file or an archive: 0, or -1 after a message. */
static int
rs_scan_operand(
	const struct rs_options *options,
	struct rs_totals *totals,
	const char *path)
{
	struct rs_file file;
	unsigned char *bytes;
	uint64_t size;
	int archive;
	int thin;
	int status;

	/* Reads the whole file. */
	bytes = rs_read_file(path, &size);
	if (bytes == NULL) {
		fprintf(stderr, "rvcscan: %s: cannot be read\n", path);
		return -1;
	}

	/* A thin archive names its members elsewhere, which the tool does not follow. */
	thin = 1;
	if (size >= 8)
		thin = memcmp(bytes, "!<thin>\n", 8);
	if (thin == 0) {
		fprintf(stderr, "rvcscan: %s: a thin archive cannot be read\n", path);
		free(bytes);
		return -1;
	}

	/* An archive is read member by member. */
	archive = 1;
	if (size >= 8)
		archive = memcmp(bytes, "!<arch>\n", 8);
	if (archive == 0) {
		status = rs_scan_archive(options, totals, path, bytes, size);
		free(bytes);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Anything else is an ELF file. */
	memset(&file, 0, sizeof(file));
	file.bytes = bytes;
	file.size = size;
	file.name = path;
	status = rs_scan_elf(options, totals, &file);
	free(bytes);
	if (status != 0)
		return -1;

	/* Succeeded: the file was judged. */
	return 0;
}

/* Reads a whole file into memory and stores its size: the bytes, or NULL. */
static unsigned char *
rs_read_file(
	const char *path,
	uint64_t *size)
{
	FILE *stream;
	unsigned char *bytes;
	long length;
	size_t read_count;
	int status;

	/* Opens the file and finds its length. */
	stream = fopen(path, "rb");
	if (stream == NULL)
		return NULL;
	status = fseek(stream, 0L, SEEK_END);
	if (status != 0) {
		fclose(stream);
		return NULL;
	}
	length = ftell(stream);
	if (length < 0 || (unsigned long)length > RS_MAX_FILE_SIZE) {
		fclose(stream);
		return NULL;
	}
	status = fseek(stream, 0L, SEEK_SET);
	if (status != 0) {
		fclose(stream);
		return NULL;
	}

	/* Reads it in one piece; an empty file still has a buffer. */
	bytes = malloc((size_t)length + 1U);
	if (bytes == NULL) {
		fclose(stream);
		return NULL;
	}
	read_count = fread(bytes, 1, (size_t)length, stream);
	fclose(stream);
	if (read_count != (size_t)length) {
		free(bytes);
		return NULL;
	}

	/* Succeeded: the bytes are the caller's. */
	*size = (uint64_t)length;
	return bytes;
}

/* Scans the ELF members of an archive: 0, or -1 after a message. */
static int
rs_scan_archive(
	const struct rs_options *options,
	struct rs_totals *totals,
	const char *path,
	const unsigned char *bytes,
	uint64_t size)
{
	struct rs_file file;
	const unsigned char *header;
	const unsigned char *data;
	const unsigned char *names;
	char name[256];
	uint64_t offset;
	uint64_t member_size;
	uint64_t data_size;
	uint64_t names_size;
	int status;
	int kind;
	int elf;
	int bad;

	/* Walks the members, which follow each other on even offsets. */
	names = NULL;
	names_size = 0;
	bad = 0;
	offset = 8;
	while (offset < size) {
		/* A member begins with a header of 60 bytes that ends with a fixed pair. */
		status = rs_fits(offset, 60, size);
		if (status == 0)
			break;
		header = bytes + offset;
		if (header[58] != '`' || header[59] != '\n')
			break;
		status = rs_decimal(header + 48, 10, &member_size);
		if (status != 0)
			break;
		status = rs_fits(offset + 60, member_size, size);
		if (status == 0)
			break;
		data = header + 60;
		data_size = member_size;

		/* The special members: the long names and the symbol tables. */
		kind = rs_member_name(header, names, names_size, &data, &data_size, name, sizeof(name));
		if (kind < 0)
			break;
		if (kind == 2) {
			names = data;
			names_size = data_size;
		}

		/* An ordinary member that is an ELF file is judged; any other is skipped. */
		elf = 1;
		if (kind == 0 && data_size >= 4)
			elf = memcmp(data, "\177ELF", 4);
		if (elf == 0) {
			memset(&file, 0, sizeof(file));
			file.bytes = data;
			file.size = data_size;
			file.name = path;
			file.member = name;
			status = rs_scan_elf(options, totals, &file);
			if (status != 0)
				bad = 1;
		}

		/* The next member begins on an even offset. */
		offset += 60 + member_size + (member_size & 1U);
	}

	/* A walk that stopped before the end met a broken header. */
	if (offset < size) {
		fprintf(stderr, "rvcscan: %s: broken archive\n", path);
		return -1;
	}

	/* A member that could not be read makes the archive unread. */
	if (bad != 0)
		return -1;

	/* Succeeded: every ELF member was judged. */
	return 0;
}

/*
 * Works out the name of an archive member and narrows data to its contents:
 * 0 for an ordinary member, 1 for a symbol table, 2 for the table of long
 * names, -1 when the header is broken.
 */
static int
rs_member_name(
	const unsigned char *header,
	const unsigned char *names,
	uint64_t names_size,
	const unsigned char **data,
	uint64_t *data_size,
	char *name,
	size_t capacity)
{
	uint64_t position;
	uint64_t length;
	size_t used;
	int different;
	int status;

	name[0] = '\0';

	/* The GNU table of long names and the symbol tables. */
	different = memcmp(header, "// ", 3);
	if (different == 0)
		return 2;
	different = memcmp(header, "/ ", 2);
	if (different == 0)
		return 1;
	different = memcmp(header, "/SYM64/ ", 8);
	if (different == 0)
		return 1;
	different = memcmp(header, "__.SYMDEF", 9);
	if (different == 0)
		return 1;

	/* A GNU long name: an offset in the table of long names, ended by "/" and a newline. */
	if (header[0] == '/') {
		status = rs_decimal(header + 1, 15, &position);
		if (status != 0 || position >= names_size)
			return -1;
		for (used = 0; used + 1 < capacity; used++) {
			if (position + used >= names_size || names[position + used] == '\n')
				break;
			name[used] = (char)names[position + used];
		}
		if (used > 0 && name[used - 1] == '/')
			used--;
		name[used] = '\0';
		return 0;
	}

	/* A BSD long name: its length in the header, the name before the contents. */
	different = memcmp(header, "#1/", 3);
	if (different == 0) {
		status = rs_decimal(header + 3, 13, &length);
		if (status != 0 || length > *data_size)
			return -1;
		for (used = 0;
		     used + 1 < capacity &&
		     used < length &&
		     (*data)[used] != '\0';
		     used++)
			name[used] = (char)(*data)[used];
		name[used] = '\0';
		*data += length;
		*data_size -= length;
		return 0;
	}

	/* A short name ends at "/" or at the trailing spaces. */
	for (used = 0;
	     used < 16 &&
	     used + 1 < capacity &&
	     header[used] != '/';
	     used++)
		name[used] = (char)header[used];
	while (used > 0 && name[used - 1] == ' ')
		used--;
	name[used] = '\0';

	/* Succeeded: an ordinary member. */
	return 0;
}

/* Reads a decimal field of an archive header, padded with spaces: 0, or -1. */
static int
rs_decimal(
	const unsigned char *field,
	size_t length,
	uint64_t *value)
{
	uint64_t result;
	size_t index;

	/* The digits come first. */
	result = 0;
	for (index = 0;
	     index < length &&
	     field[index] >= '0' &&
	     field[index] <= '9';
	     index++)
		result = result * 10 + (uint64_t)(field[index] - '0');
	if (index == 0)
		return -1;

	/* Only spaces follow. */
	for (; index < length; index++) {
		if (field[index] != ' ')
			return -1;
	}

	/* Succeeded: the number. */
	*value = result;
	return 0;
}

/* Judges one ELF file: 0, or -1 after a message when it cannot be read. */
static int
rs_scan_elf(
	const struct rs_options *options,
	struct rs_totals *totals,
	struct rs_file *file)
{
	struct rs_section section;
	struct rs_symbol *symbols;
	const char *section_name;
	uint64_t count;
	uint64_t index;
	uint64_t first;
	uint64_t last;
	uint64_t table_index;
	uint32_t flags;
	int status;

	/* The header of a riscv64 file. */
	status = rs_read_header(file);
	if (status != 0) {
		rs_print_name(stderr, file);
		fprintf(stderr, ": not a riscv64 ELF file\n");
		return -1;
	}
	totals->files++;

	/* An object that says it holds compressed code fails whatever its sections are. */
	flags = rs_get32(file->bytes + 48);
	if ((flags & RS_EF_RISCV_RVC) != 0) {
		totals->compressed++;
		file->reported++;
		rs_print_name(stdout, file);
		printf(": the e_flags have the RVC bit\n");
	}

	/* Finds the symbol table. */
	table_index = 0;
	for (index = 1; index < file->section_count; index++) {
		status = rs_read_section(file, index, &section);
		if (status != 0)
			return -1;
		if (section.type == RS_SHT_SYMTAB) {
			table_index = index;
			break;
		}
	}

	/* Without one there are no mapping symbols to judge by. */
	if (table_index == 0) {
		totals->no_symtab++;
		rs_print_name(stdout, file);
		printf(": cannot be judged: no .symtab\n");
		return 0;
	}

	/* Reads the symbols that lie in sections, in the order of the sections and offsets. */
	status = rs_load_symbols(file, table_index, &symbols, &count);
	if (status != 0) {
		rs_print_name(stderr, file);
		fprintf(stderr, ": bad symbol table\n");
		return -1;
	}

	/* Reads each executable section; first and last bound its symbols. */
	first = 0;
	for (index = 1; index < file->section_count; index++) {
		status = rs_read_section(file, index, &section);
		if (status != 0) {
			free(symbols);
			return -1;
		}
		while (first < count && symbols[first].section < index)
			first++;
		last = first;
		while (last < count && symbols[last].section == index)
			last++;

		/* Only code with contents in the file is judged. */
		if (section.type != RS_SHT_PROGBITS || (section.flags & RS_SHF_EXECINSTR) == 0)
			continue;
		status = rs_fits(section.offset, section.size, file->size);
		if (status == 0) {
			rs_print_name(stderr, file);
			fprintf(stderr, ": a section runs past the end of the file\n");
			free(symbols);
			return -1;
		}
		section_name = rs_section_name(file, &section);
		rs_scan_section(options, totals, file, &section, section_name, symbols + first, last - first);
	}
	free(symbols);

	/* The failures past the first ones are only counted. */
	if (file->reported > RS_LINES_PER_FILE) {
		rs_print_name(stdout, file);
		printf(": %lu more failures\n", file->reported - RS_LINES_PER_FILE);
	}

	/* Succeeded: the file was judged. */
	return 0;
}

/* Checks the ELF header and notes the section table: 0, or -1. */
static int
rs_read_header(
	struct rs_file *file)
{
	const unsigned char *bytes;
	struct rs_section zero;
	unsigned entry_size;
	unsigned machine;
	int different;
	int status;

	/* A 64-bit little-endian RISC-V file of a kind the tool reads. */
	bytes = file->bytes;
	if (file->size < RS_HEADER_SIZE)
		return -1;
	different = memcmp(bytes, "\177ELF", 4);
	if (different != 0)
		return -1;
	if (bytes[4] != RS_ELFCLASS64 || bytes[5] != RS_ELFDATA2LSB)
		return -1;
	file->type = rs_get16(bytes + 16);
	machine = rs_get16(bytes + 18);
	if (machine != RS_EM_RISCV)
		return -1;
	if (file->type != RS_ET_REL &&
	    file->type != RS_ET_EXEC &&
	    file->type != RS_ET_DYN)
		return -1;

	/* The section table. */
	file->section_offset = rs_get64(bytes + 40);
	entry_size = rs_get16(bytes + 58);
	file->section_count = rs_get16(bytes + 60);
	file->names_index = rs_get16(bytes + 62);
	/* A file without one has no symbol table either, and is reported so. */
	if (file->section_offset == 0) {
		file->section_count = 0;
		return 0;
	}
	if (entry_size != RS_SECTION_SIZE)
		return -1;

	/* Large counts and indices are kept in the first section header. */
	if (file->section_count == 0 || file->names_index == RS_SHN_XINDEX) {
		status = rs_fits(file->section_offset, RS_SECTION_SIZE, file->size);
		if (status == 0)
			return -1;
		file->section_count = 1;
		status = rs_read_section(file, 0, &zero);
		if (status != 0)
			return -1;
		file->section_count = rs_get16(bytes + 60);
		if (file->section_count == 0)
			file->section_count = zero.size;
		if (file->names_index == RS_SHN_XINDEX)
			file->names_index = zero.link;
	}

	/* The whole table lies in the file. */
	if (file->section_count > file->size / RS_SECTION_SIZE)
		return -1;
	status = rs_fits(file->section_offset, file->section_count * RS_SECTION_SIZE, file->size);
	if (status == 0)
		return -1;

	/* Succeeded: the header is good. */
	return 0;
}

/* Reads section header number index: 0, or -1 when there is no such section. */
static int
rs_read_section(
	const struct rs_file *file,
	uint64_t index,
	struct rs_section *section)
{
	const unsigned char *bytes;

	/* The header table was checked to lie in the file. */
	if (index >= file->section_count)
		return -1;
	bytes = file->bytes + file->section_offset + index * RS_SECTION_SIZE;

	section->name = rs_get32(bytes);
	section->type = rs_get32(bytes + 4);
	section->flags = rs_get64(bytes + 8);
	section->address = rs_get64(bytes + 16);
	section->offset = rs_get64(bytes + 24);
	section->size = rs_get64(bytes + 32);
	section->link = rs_get32(bytes + 40);
	section->entry_size = rs_get64(bytes + 56);

	/* Succeeded: the header is read. */
	return 0;
}

/* Reads the symbols of the table that lie in sections, sorted by section and offset: 0, or -1. */
static int
rs_load_symbols(
	const struct rs_file *file,
	uint64_t table_index,
	struct rs_symbol **symbols,
	uint64_t *count)
{
	struct rs_section table;
	struct rs_section strings;
	struct rs_section extended;
	struct rs_section home;
	struct rs_section candidate;
	struct rs_symbol *list;
	const unsigned char *entry;
	const char *name;
	const unsigned char *end;
	uint64_t total;
	uint64_t index;
	uint64_t used;
	uint64_t value;
	uint64_t scan;
	uint32_t name_offset;
	uint32_t number;
	unsigned shndx;
	int has_extended;
	int status;

	/* The table and its names. */
	status = rs_read_section(file, table_index, &table);
	if (status != 0 || table.entry_size != RS_SYMBOL_SIZE)
		return -1;
	status = rs_fits(table.offset, table.size, file->size);
	if (status == 0)
		return -1;
	status = rs_read_section(file, table.link, &strings);
	if (status != 0)
		return -1;
	status = rs_fits(strings.offset, strings.size, file->size);
	if (status == 0)
		return -1;

	/* The extended section indices, when the file has them. */
	has_extended = 0;
	for (scan = 1; scan < file->section_count; scan++) {
		status = rs_read_section(file, scan, &candidate);
		if (status != 0)
			return -1;
		if (candidate.type == RS_SHT_SYMTAB_SHNDX && candidate.link == table_index) {
			extended = candidate;
			has_extended = 1;
		}
	}
	if (has_extended != 0) {
		status = rs_fits(extended.offset, extended.size, file->size);
		if (status == 0)
			return -1;
	}

	/* One place for each symbol of the table. */
	total = table.size / RS_SYMBOL_SIZE;
	list = malloc((size_t)(total + 1) * sizeof(*list));
	if (list == NULL)
		return -1;

	/* Takes each symbol after the null one that lies in a section. */
	used = 0;
	for (index = 1; index < total; index++) {
		entry = file->bytes + table.offset + index * RS_SYMBOL_SIZE;
		name_offset = rs_get32(entry);
		shndx = rs_get16(entry + 6);
		value = rs_get64(entry + 8);

		/* The section the symbol lies in; the reserved ones are no section. */
		number = shndx;
		if (shndx == RS_SHN_XINDEX) {
			if (has_extended == 0 || index >= extended.size / 4) {
				free(list);
				return -1;
			}
			number = rs_get32(file->bytes + extended.offset + index * 4);
		} else if (shndx >= RS_SHN_LORESERVE) {
			continue;
		}
		if (number == 0 || number >= file->section_count)
			continue;
		status = rs_read_section(file, number, &home);
		if (status != 0)
			continue;

		/* A linked file gives addresses, an object offsets. */
		if (file->type != RS_ET_REL) {
			if (value < home.address)
				continue;
			value -= home.address;
		}
		if (value > home.size)
			continue;

		/* The name, which must end inside the string table. */
		if (name_offset >= strings.size) {
			free(list);
			return -1;
		}
		name = (const char *)(file->bytes + strings.offset + name_offset);
		end = memchr(name, '\0', (size_t)(strings.size - name_offset));
		if (end == NULL) {
			free(list);
			return -1;
		}

		list[used].section = number;
		list[used].offset = value;
		list[used].index = index;
		list[used].kind = RS_KIND_OTHER;

		/* A mapping symbol is local and has no type (st_info 0, STB_LOCAL and STT_NOTYPE); a function of the same name is none. */
		if (entry[4] == 0) {
			if (name[0] == '$' && name[1] == 'x')
				list[used].kind = RS_KIND_CODE;
			if (name[0] == '$' &&
			    name[1] == 'd' &&
			    (name[2] == '\0' || name[2] == '.'))
				list[used].kind = RS_KIND_DATA;
		}
		used++;
	}

	/* The regions of a section are read in the order of their offsets. */
	qsort(list, (size_t)used, sizeof(*list), rs_compare_symbols);

	/* Succeeded: the list is the caller's. */
	*symbols = list;
	*count = used;
	return 0;
}

/* Orders symbols by section, then offset, then place in the table. */
static int
rs_compare_symbols(
	const void *left,
	const void *right)
{
	const struct rs_symbol *first;
	const struct rs_symbol *second;

	first = left;
	second = right;

	/* The section decides first. */
	if (first->section < second->section)
		return -1;
	if (first->section > second->section)
		return 1;

	/* Then the offset. */
	if (first->offset < second->offset)
		return -1;
	if (first->offset > second->offset)
		return 1;

	/* Symbols at one offset keep the order of the table. */
	if (first->index < second->index)
		return -1;
	if (first->index > second->index)
		return 1;

	/* The same symbol. */
	return 0;
}

/* Reads an executable section region by region, as its mapping symbols divide it. */
static void
rs_scan_section(
	const struct rs_options *options,
	struct rs_totals *totals,
	struct rs_file *file,
	const struct rs_section *section,
	const char *section_name,
	const struct rs_symbol *symbols,
	uint64_t count)
{
	uint64_t index;
	uint64_t from;
	uint64_t start;
	uint64_t end;
	int kind;

	/* A section begins with instructions until a mapping symbol says otherwise. */
	from = 0;
	start = 0;
	kind = RS_KIND_CODE;
	for (index = 0; index <= count; index++) {
		/* The region ends at the next mapping symbol, or at the end of the section. */
		if (index < count && symbols[index].kind == RS_KIND_OTHER)
			continue;
		end = section->size;
		if (index < count)
			end = symbols[index].offset;
		if (end > start) {
			if (kind == RS_KIND_CODE)
				rs_scan_code(options, totals, file, section, section_name, symbols, count, from, start, end);
			else
				rs_scan_data(options, totals, file, section, section_name, start, end);
		}

		/* The next region starts with the symbol's kind, and its symbols from that one on. */
		if (index < count) {
			from = index;
			start = end;
			kind = symbols[index].kind;
		}
	}
}

/* Reads a region of instructions from start to end of the section; no symbol before number from lies past start. */
static void
rs_scan_code(
	const struct rs_options *options,
	struct rs_totals *totals,
	struct rs_file *file,
	const struct rs_section *section,
	const char *section_name,
	const struct rs_symbol *symbols,
	uint64_t count,
	uint64_t from,
	uint64_t start,
	uint64_t end)
{
	const unsigned char *bytes;
	uint64_t position;
	uint64_t next;
	uint64_t limit;
	uint64_t nonzero;
	uint64_t padding;
	uint32_t word;
	uint32_t opcode;
	int boundary;
	int floating;
	int seen_compressed;
	int counted;

	bytes = file->bytes + section->offset;

	/* A region starts on a multiple of four; counted says that the region is in the misplaced count already. */
	seen_compressed = 0;
	counted = 0;
	if ((section->address + start) % 4 != 0) {
		counted = 1;
		totals->misplaced++;
		rs_report(file, section_name, start, "instructions do not start on a multiple of four");
	}

	/* Walks the instructions; boundary says that position follows an instruction or starts the region. */
	position = start;
	next = from;
	nonzero = start;
	padding = 0;
	boundary = 1;
	while (position < end) {
		/* In a linked file, zeros up to the next symbol or the end of the section are padding. */
		if (options->linked != 0 &&
		    (boundary != 0 || (section->address + position) % 4 == 0) &&
		    bytes[position] == 0) {
			while (next < count && symbols[next].offset <= position)
				next++;
			limit = section->size;
			if (next < count)
				limit = symbols[next].offset;
			if (limit > end)
				limit = end;
			if (nonzero < position)
				nonzero = position;
			while (nonzero < limit && bytes[nonzero] == 0)
				nonzero++;
			if (nonzero >= limit && limit > position) {
				padding += limit - position;
				position = limit;
				boundary = 1;
				continue;
			}
		}

		/* The low two bits 11 begin a four-byte instruction; anything else is a compressed one. */
		if (end - position < 2)
			break;
		if ((bytes[position] & 3) != 3) {
			totals->compressed++;
			rs_report(file, section_name, position, "compressed instruction");
			seen_compressed = 1;
			position += 2;
			boundary = 0;
			continue;
		}
		if (end - position < 4)
			break;
		word = rs_get32(bytes + position);
		totals->instructions++;

		/*
		 * Every instruction begins on a multiple of four, also after
		 * padding of the linker.  The shift a compressed instruction
		 * leaves behind it is that failure, not another one.
		 */
		if (counted == 0 &&
		    seen_compressed == 0 &&
		    (section->address + position) % 4 != 0) {
			counted = 1;
			totals->misplaced++;
			rs_report(file, section_name, position, "instruction does not begin on a multiple of four");
		}

		/*
		 * The fused multiply-add instructions and the square root.
		 *
		 * Values referenced: the RISC-V ISA manual, the F and D opcode
		 * tables: MADD, MSUB, NMSUB and NMADD have the major opcodes
		 * 0x43, 0x47, 0x4b and 0x4f; FSQRT is OP-FP (0x53) with funct5
		 * 01011.
		 */
		opcode = word & 0x7fU;
		floating = 0;
		if (opcode == 0x43U ||
		    opcode == 0x47U ||
		    opcode == 0x4bU ||
		    opcode == 0x4fU)
			floating = 1;
		if (opcode == 0x53U && (word >> 27) == 0x0bU)
			floating = 1;
		if (floating != 0) {
			totals->fp++;
			if (options->allow_fp == 0)
				rs_report(file, section_name, position, "fused multiply-add or square root");
		}
		position += 4;
		boundary = 1;
	}
	totals->padding_bytes += (unsigned long)padding;

	/* A region holds whole instructions. */
	if (counted == 0 && (end - start - padding) % 4 != 0) {
		totals->misplaced++;
		rs_report(file, section_name, start, "the length of the instructions is not a multiple of four");
	}
}

/* Counts a region of data, lists it when asked, and checks that it starts and ends on a multiple of four. */
static void
rs_scan_data(
	const struct rs_options *options,
	struct rs_totals *totals,
	struct rs_file *file,
	const struct rs_section *section,
	const char *section_name,
	uint64_t start,
	uint64_t end)
{
	/* Data in code is reported, and its place is judged: a half word could hide a compressed instruction. */
	totals->data_regions++;
	totals->data_bytes += (unsigned long)(end - start);
	if (options->list_data != 0) {
		rs_print_name(stdout, file);
		printf(": %s+0x%lx: %lu bytes of data\n", section_name, (unsigned long)start, (unsigned long)(end - start));
	}
	if ((section->address + start) % 4 != 0) {
		totals->misplaced++;
		rs_report(file, section_name, start, "data does not start on a multiple of four");
	} else if ((end - start) % 4 != 0) {
		totals->misplaced++;
		rs_report(file, section_name, start, "the length of the data is not a multiple of four");
	}
}

/* Writes one failure of a file, or only counts it past the first ones. */
static void
rs_report(
	struct rs_file *file,
	const char *section_name,
	uint64_t offset,
	const char *reason)
{
	file->reported++;
	if (file->reported > RS_LINES_PER_FILE)
		return;
	rs_print_name(stdout, file);
	printf(": %s+0x%lx: %s\n", section_name, (unsigned long)offset, reason);
}

/* Writes the name of a file to the stream its message goes to, with the archive member when it is one. */
static void
rs_print_name(
	FILE *stream,
	const struct rs_file *file)
{
	fprintf(stream, "%s", file->name);
	if (file->member != NULL)
		fprintf(stream, "(%s)", file->member);
}

/* Returns the name of a section, "?" when it cannot be read. */
static const char *
rs_section_name(
	const struct rs_file *file,
	const struct rs_section *section)
{
	struct rs_section strings;
	const char *name;
	const unsigned char *end;
	int status;

	/* The section of the names. */
	status = rs_read_section(file, file->names_index, &strings);
	if (status != 0)
		return "?";
	status = rs_fits(strings.offset, strings.size, file->size);
	if (status == 0 || section->name >= strings.size)
		return "?";

	/* The name must end inside it. */
	name = (const char *)(file->bytes + strings.offset + section->name);
	end = memchr(name, '\0', (size_t)(strings.size - section->name));
	if (end == NULL)
		return "?";

	/* Succeeded: the name. */
	return name;
}

/* Tells whether length bytes at offset lie inside size bytes: 1 or 0. */
static int
rs_fits(
	uint64_t offset,
	uint64_t length,
	uint64_t size)
{
	/* The offset inside, and the length inside what is left. */
	if (offset > size)
		return 0;
	if (length > size - offset)
		return 0;

	/* It fits. */
	return 1;
}

/* Reads two bytes, least significant first. */
static unsigned
rs_get16(
	const unsigned char *bytes)
{
	return (unsigned)bytes[0] | ((unsigned)bytes[1] << 8);
}

/* Reads four bytes, least significant first. */
static uint32_t
rs_get32(
	const unsigned char *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Reads eight bytes, least significant first. */
static uint64_t
rs_get64(
	const unsigned char *bytes)
{
	return (uint64_t)rs_get32(bytes) | ((uint64_t)rs_get32(bytes + 4) << 32);
}
