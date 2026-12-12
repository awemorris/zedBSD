/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the independent ELF dump with ELF images worked out by hand from the generic ABI.
 *
 * Every image is laid out byte by byte from the field positions of the
 * generic ABI (the ELF header, section header, symbol, relocation, program
 * header and dynamic entry structures), written to a temporary file and
 * dumped by the tool in a child process.  The expected lines were worked
 * out by hand from the same positions, not taken from any tool's output.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

/*
 * The tool's source is compiled into this program with its main renamed, so
 * that each test run can call it in a child process: the tool ends the
 * process on a damaged file, and a child is the cheap way to observe that
 * under the sanitizers this program is built with.
 */
#define main elfdump_main
#include "tests/elfdump.c"
#undef main

/* The largest image any test builds, in bytes. */
#define IMAGE_CAPACITY 2048

/* The largest output of elfdump the tests keep, in bytes. */
#define OUTPUT_CAPACITY 16384

/* The size of one section header in the generic ABI, in bytes. */
#define SECTION_HEADER_SIZE 64

/*
 * The ELF image being built by hand.
 *
 * Each build function clears it, fills the fields it needs and sets
 * image_length; it is then handed to elfdump through a temporary file.
 */
static unsigned char image_bytes[IMAGE_CAPACITY];

/* The number of bytes of image_bytes that belong to the image. */
static size_t image_length;

/*
 * The state of the xorshift64* generator of the fuzz test.
 *
 * It starts from a fixed value so that the corrupted images are the same
 * on every run.
 */
static uint64_t fuzz_state_high;
static uint64_t fuzz_state_low;

static void put_u16(size_t offset, unsigned int value);
static void put_u32(size_t offset, uint32_t value);
static void put_u64(size_t offset, uint32_t high, uint32_t low);
static void put_text(size_t offset, const char *text, size_t length);
static void put_elf_header(unsigned int type, unsigned int machine, uint32_t entry, size_t program_offset, size_t section_offset, unsigned int program_count, unsigned int section_count, unsigned int name_index);
static void put_section(size_t section_offset, unsigned int index, uint32_t name, uint32_t type, uint32_t flags, uint32_t address, uint32_t offset, uint32_t size, uint32_t link, uint32_t info, uint32_t align, uint32_t entry_size);
static void put_symbol(size_t offset, uint32_t name, unsigned int info, unsigned int other, unsigned int shndx, uint32_t value, uint32_t size);
static void put_program_header(size_t offset, uint32_t type, uint32_t flags, uint32_t file_offset, uint32_t address, uint32_t file_size, uint32_t memory_size, uint32_t align);
static void run_command(const char *arguments, char *output, size_t output_size, int *status);
static void run_image(const char *option_text, size_t length, char *output, size_t output_size, int *status);
static void check_lines(const char *output, const char *const *expected, size_t count);
static void build_empty_object(void);
static void build_object(void);
static void build_relocatable(unsigned int machine, uint32_t first_type, uint32_t second_type, int with_addends);
static void build_executable(void);
static void build_shared_object(void);
static uint32_t fuzz_next(void);

/*
 * Writes a 16-bit little-endian value into the image.
 */
static void
put_u16(
	size_t offset,
	unsigned int value)
{
	/* Writes the low byte first, as the little-endian data encoding says. */
	image_bytes[offset] = (unsigned char)(value & 0xff);
	image_bytes[offset + 1] = (unsigned char)((value >> 8) & 0xff);
}

/*
 * Writes a 32-bit little-endian value into the image.
 */
static void
put_u32(
	size_t offset,
	uint32_t value)
{
	/* Writes the four bytes, the low byte first. */
	image_bytes[offset] = (unsigned char)(value & 0xff);
	image_bytes[offset + 1] = (unsigned char)((value >> 8) & 0xff);
	image_bytes[offset + 2] = (unsigned char)((value >> 16) & 0xff);
	image_bytes[offset + 3] = (unsigned char)((value >> 24) & 0xff);
}

/*
 * Writes a 64-bit little-endian value into the image, given as two halves.
 */
static void
put_u64(
	size_t offset,
	uint32_t high,
	uint32_t low)
{
	/* Writes the low half first, then the high half. */
	put_u32(offset, low);
	put_u32(offset + 4, high);
}

/*
 * Copies length bytes of text, the terminating NUL included when the
 * length counts it, into the image.
 */
static void
put_text(
	size_t offset,
	const char *text,
	size_t length)
{
	/* Copies the bytes. */
	memcpy(image_bytes + offset, text, length);
}

/*
 * Clears the image and writes an ELF header for a 64-bit little-endian file.
 *
 * Positions are from the ELF header figure of the generic ABI: e_type 16,
 * e_machine 18, e_version 20, e_entry 24, e_phoff 32, e_shoff 40, e_flags
 * 48, e_ehsize 52, e_phentsize 54, e_phnum 56, e_shentsize 58, e_shnum 60,
 * e_shstrndx 62.
 */
static void
put_elf_header(
	unsigned int type,
	unsigned int machine,
	uint32_t entry,
	size_t program_offset,
	size_t section_offset,
	unsigned int program_count,
	unsigned int section_count,
	unsigned int name_index)
{
	/* Clears the whole image so that unwritten bytes are zero. */
	memset(image_bytes, 0, sizeof(image_bytes));

	/* Writes the identification bytes: magic, 64-bit class, little endian, version 1. */
	image_bytes[0] = 0x7f;
	image_bytes[1] = 'E';
	image_bytes[2] = 'L';
	image_bytes[3] = 'F';
	image_bytes[4] = 2;
	image_bytes[5] = 1;
	image_bytes[6] = 1;

	/* Writes the type, the machine and the version. */
	put_u16(16, type);
	put_u16(18, machine);
	put_u32(20, 1);

	/* Writes the entry address and the offsets of the two tables. */
	put_u64(24, 0, entry);
	put_u64(32, 0, (uint32_t)program_offset);
	put_u64(40, 0, (uint32_t)section_offset);

	/* Writes the sizes of the header and of the table entries. */
	put_u16(52, 64);
	put_u16(54, 56);
	put_u16(58, SECTION_HEADER_SIZE);

	/* Writes the counts and the section name table index. */
	put_u16(56, program_count);
	put_u16(60, section_count);
	put_u16(62, name_index);
}

/*
 * Writes one section header (Elf64_Shdr) into the section header table.
 *
 * Positions: sh_name 0, sh_type 4, sh_flags 8, sh_addr 16, sh_offset 24,
 * sh_size 32, sh_link 40, sh_info 44, sh_addralign 48, sh_entsize 56.
 */
static void
put_section(
	size_t section_offset,
	unsigned int index,
	uint32_t name,
	uint32_t type,
	uint32_t flags,
	uint32_t address,
	uint32_t offset,
	uint32_t size,
	uint32_t link,
	uint32_t info,
	uint32_t align,
	uint32_t entry_size)
{
	size_t base;

	/* Finds the header of this section in the table. */
	base = section_offset + (size_t)index * SECTION_HEADER_SIZE;

	/* Writes the fields at their positions. */
	put_u32(base, name);
	put_u32(base + 4, type);
	put_u64(base + 8, 0, flags);
	put_u64(base + 16, 0, address);
	put_u64(base + 24, 0, offset);
	put_u64(base + 32, 0, size);
	put_u32(base + 40, link);
	put_u32(base + 44, info);
	put_u64(base + 48, 0, align);
	put_u64(base + 56, 0, entry_size);
}

/*
 * Writes one symbol (Elf64_Sym) at the offset.
 *
 * Positions: st_name 0, st_info 4, st_other 5, st_shndx 6, st_value 8,
 * st_size 16.
 */
static void
put_symbol(
	size_t offset,
	uint32_t name,
	unsigned int info,
	unsigned int other,
	unsigned int shndx,
	uint32_t value,
	uint32_t size)
{
	/* Writes the fields at their positions. */
	put_u32(offset, name);
	image_bytes[offset + 4] = (unsigned char)info;
	image_bytes[offset + 5] = (unsigned char)other;
	put_u16(offset + 6, shndx);
	put_u64(offset + 8, 0, value);
	put_u64(offset + 16, 0, size);
}

/*
 * Writes one program header (Elf64_Phdr) at the offset, with the virtual
 * and physical addresses equal.
 *
 * Positions: p_type 0, p_flags 4, p_offset 8, p_vaddr 16, p_paddr 24,
 * p_filesz 32, p_memsz 40, p_align 48.
 */
static void
put_program_header(
	size_t offset,
	uint32_t type,
	uint32_t flags,
	uint32_t file_offset,
	uint32_t address,
	uint32_t file_size,
	uint32_t memory_size,
	uint32_t align)
{
	/* Writes the fields at their positions. */
	put_u32(offset, type);
	put_u32(offset + 4, flags);
	put_u64(offset + 8, 0, file_offset);
	put_u64(offset + 16, 0, address);
	put_u64(offset + 24, 0, address);
	put_u64(offset + 32, 0, file_size);
	put_u64(offset + 40, 0, memory_size);
	put_u64(offset + 48, 0, align);
}

/*
 * Runs the tool's main in a child process with the arguments, and collects
 * what the child writes to the standard output and the standard error,
 * and its exit status.
 *
 * The arguments are one string split at single spaces, so no argument may
 * contain a space.  The status is 255 when the child ended on a signal.
 */
static void
run_command(
	const char *arguments,
	char *output,
	size_t output_size,
	int *status)
{
	char copy[512];
	char *vector[16];
	char *word;
	int count;
	int pipe_ends[2];
	pid_t child;
	ssize_t received;
	size_t total;
	int raw_status;
	int exited;
	int error;
	int result;

	/* Starts with an empty output and an unknown status. */
	output[0] = '\0';
	*status = -1;

	/* Splits the arguments at spaces, behind the program name. */
	strcpy(copy, arguments);
	vector[0] = "elfdump";
	count = 1;
	word = strtok(copy, " ");
	while (word != NULL && count < 15) {
		vector[count] = word;
		count++;
		word = strtok(NULL, " ");
	}
	vector[count] = NULL;

	/* Makes the pipe the child writes into, and empties the parent's buffered output first so the child does not repeat it. */
	error = pipe(pipe_ends);
	CHECK_I64(error, 0);
	if (error != 0)
		return;
	fflush(stdout);
	fflush(stderr);

	/* Starts the child. */
	child = fork();
	CHECK(child >= 0);
	if (child < 0)
		return;

	/* In the child: sends both output streams into the pipe and runs the tool. */
	if (child == 0) {
		check_child_no_core();
		close(pipe_ends[0]);
		dup2(pipe_ends[1], 1);
		dup2(pipe_ends[1], 2);
		close(pipe_ends[1]);
		result = elfdump_main(count, vector);
		fflush(stdout);
		_exit(result);
	}

	/* In the parent: reads everything the child wrote, up to the capacity of the buffer. */
	close(pipe_ends[1]);
	total = 0;
	for (;;) {
		received = read(pipe_ends[0], output + total, output_size - 1 - total);
		if (received <= 0)
			break;
		total += (size_t)received;
	}
	output[total] = '\0';
	close(pipe_ends[0]);

	/* Waits for the child and takes its exit status; a signal counts as 255. */
	waitpid(child, &raw_status, 0);
	*status = 255;
	exited = WIFEXITED(raw_status);
	if (exited)
		*status = WEXITSTATUS(raw_status);
}

/*
 * Writes the first length bytes of the image to a temporary file and runs
 * the tool on it with the options.
 */
static void
run_image(
	const char *option_text,
	size_t length,
	char *output,
	size_t output_size,
	int *status)
{
	const char *temporary;
	char path[256];
	char arguments[512];
	FILE *file;
	size_t written;
	int error;

	/* Chooses the temporary directory and a name no other process uses. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	sprintf(path, "%s/zcc-elfdump-%lu.bin", temporary, (unsigned long)getpid());

	/* Writes the image to the file. */
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL) {
		output[0] = '\0';
		*status = -1;
		return;
	}
	written = fwrite(image_bytes, 1, length, file);
	CHECK_U64(written, length);
	fclose(file);

	/* Runs the dump on the file. */
	sprintf(arguments, "%s %s", option_text, path);
	run_command(arguments, output, output_size, status);

	/* Removes the file this call made. */
	error = remove(path);
	CHECK_U64(error, 0);
}

/*
 * Compares the output with the expected lines, one check for each line
 * and one for the number of lines.
 */
static void
check_lines(
	const char *output,
	const char *const *expected,
	size_t count)
{
	char copy[OUTPUT_CAPACITY];
	char *line;
	char *newline;
	size_t index;

	/* Works on a copy so the lines can be ended in place. */
	strcpy(copy, output);

	/* Compares each line of the output with the expected line of the same number. */
	index = 0;
	line = copy;
	while (*line != '\0') {
		newline = strchr(line, '\n');
		if (newline != NULL)
			*newline = '\0';
		if (index < count)
			CHECK_STR(line, expected[index]);
		index++;
		if (newline == NULL)
			break;
		line = newline + 1;
	}

	/* Requires the output to have exactly as many lines as expected. */
	CHECK_U64(index, count);
}

/*
 * Builds an empty relocatable file: no sections but the null section and
 * the section name table.
 *
 * Layout: header 0..63, the name table bytes at 64 ("\0.shstrtab\0", 11
 * bytes), the section header table at 80 with two entries.
 */
static void
build_empty_object(void)
{
	/* Writes the header: ET_REL (1), EM_X86_64 (62), two sections, names in section header 1. */
	put_elf_header(1, 62, 0, 0, 80, 0, 2, 1);

	/* Writes the section name table's bytes. */
	put_text(64, "\0.shstrtab", 11);

	/* Writes section header 1, the name table: SHT_STRTAB (3), 11 bytes at offset 64. */
	put_section(80, 1, 1, 3, 0, 0, 64, 11, 0, 0, 1, 0);

	/* Records the size of the image: the table ends at 80 + 2 * 64. */
	image_length = 208;
}

/*
 * Builds a relocatable file with a text section and a symbol table of four
 * symbols (null, a file symbol, a section symbol and a global function).
 *
 * Layout: header 0..63; .text bytes at 64 (4 bytes 55 48 89 e5); .strtab
 * bytes at 68 ("\0a.c\0main\0", 10 bytes); .shstrtab bytes at 80 (33
 * bytes); .symtab at 112 (4 * 24 = 96 bytes); section headers at 208 (five
 * of them).
 */
static void
build_object(void)
{
	/* Writes the header: ET_REL, EM_X86_64, five sections, names in section header 4. */
	put_elf_header(1, 62, 0, 0, 208, 0, 5, 4);

	/* Writes the code bytes, the symbol names and the section names. */
	put_text(64, "\x55\x48\x89\xe5", 4);
	put_text(68, "\0a.c\0main", 10);
	put_text(80, "\0.text\0.symtab\0.strtab\0.shstrtab", 33);

	/* Writes symbol 1, the file name symbol: STB_LOCAL STT_FILE (0x04), absolute (SHN_ABS 0xfff1). */
	put_symbol(112 + 24, 1, 0x04, 0, 0xfff1, 0, 0);

	/* Writes symbol 2, the section symbol of section header 1: STB_LOCAL STT_SECTION (0x03). */
	put_symbol(112 + 48, 0, 0x03, 0, 1, 0, 0);

	/* Writes symbol 3, the global function main in section header 1: STB_GLOBAL STT_FUNC (0x12), 4 bytes. */
	put_symbol(112 + 72, 5, 0x12, 0, 1, 0, 4);

	/* Writes section header 1, .text: SHT_PROGBITS (1), SHF_ALLOC | SHF_EXECINSTR (6), align 16. */
	put_section(208, 1, 1, 1, 6, 0, 64, 4, 0, 0, 16, 0);

	/* Writes section header 2, .symtab: SHT_SYMTAB (2), strings in section header 3, first global symbol 3. */
	put_section(208, 2, 7, 2, 0, 0, 112, 96, 3, 3, 8, 24);

	/* Writes section header 3, .strtab, and section header 4, .shstrtab: SHT_STRTAB (3). */
	put_section(208, 3, 15, 3, 0, 0, 68, 10, 0, 0, 1, 0);
	put_section(208, 4, 23, 3, 0, 0, 80, 33, 0, 0, 1, 0);

	/* Records the size of the image: the section headers end at 208 + 5 * 64. */
	image_length = 528;
}

/*
 * Builds a relocatable file with two relocations of a machine against a
 * section that holds eight bytes of code.
 *
 * Layout: header 0..63; .text bytes at 64 (8 bytes); .strtab bytes at 72
 * ("\0printf\0", 8 bytes); .shstrtab bytes at 80; the relocation entries at
 * 128; .symtab at 176 (three symbols: null, the section symbol of .text and
 * the undefined global printf); section headers at 248 (six of them).
 *
 * Relocation 0 is at offset 1 against printf (symbol 2) with addend -4;
 * relocation 1 is at offset 0 against the section symbol (symbol 1) with
 * addend 16.  With addends the section is SHT_RELA with 24-byte entries,
 * without it SHT_REL with 16-byte entries.
 */
static void
build_relocatable(
	unsigned int machine,
	uint32_t first_type,
	uint32_t second_type,
	int with_addends)
{
	uint32_t relocation_type;
	uint32_t entry_size;
	size_t relocation_offset;

	/* Writes the header: ET_REL, the machine, six sections, names in section header 5. */
	put_elf_header(1, machine, 0, 0, 248, 0, 6, 5);

	/* Writes the code bytes and the symbol names. */
	put_text(64, "\x90\x90\x90\x90\x90\x90\x90\xc3", 8);
	put_text(72, "\0printf", 8);

	/* Chooses the kind of relocation section and the section name that goes with it. */
	if (with_addends) {
		relocation_type = 4;
		entry_size = 24;
		put_text(80, "\0.text\0.rela.text\0.symtab\0.strtab\0.shstrtab", 44);
	} else {
		relocation_type = 9;
		entry_size = 16;
		put_text(80, "\0.text\0.rel.text\0.symtab\0.strtab\0.shstrtab", 43);
	}

	/* Writes relocation 0: offset 1, symbol 2 and the type in the info word, addend -4. */
	relocation_offset = 128;
	put_u64(relocation_offset, 0, 1);
	put_u64(relocation_offset + 8, 2, first_type);
	if (with_addends)
		put_u64(relocation_offset + 16, 0xffffffff, 0xfffffffc);

	/* Writes relocation 1: offset 0, symbol 1 and the type in the info word, addend 16. */
	relocation_offset = 128 + entry_size;
	put_u64(relocation_offset, 0, 0);
	put_u64(relocation_offset + 8, 1, second_type);
	if (with_addends)
		put_u64(relocation_offset + 16, 0, 16);

	/* Writes symbol 1, the section symbol of .text, and symbol 2, the undefined global printf. */
	put_symbol(176 + 24, 0, 0x03, 0, 1, 0, 0);
	put_symbol(176 + 48, 1, 0x10, 0, 0, 0, 0);

	/* Writes section header 1, .text: SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, align 16. */
	put_section(248, 1, 1, 1, 6, 0, 64, 8, 0, 0, 16, 0);

	/* Writes section header 2, the relocations: SHF_INFO_LINK (0x40), symbols in section header 3, applying to section header 1. */
	put_section(248, 2, 7, relocation_type, 0x40, 0, 128, 2 * entry_size, 3, 1, 8, entry_size);

	/* Writes section header 3, .symtab: strings in section header 4, first global symbol 2. */
	put_section(248, 3, with_addends ? 18 : 17, 2, 0, 0, 176, 72, 4, 2, 8, 24);

	/* Writes section header 4, .strtab, and section header 5, .shstrtab. */
	put_section(248, 4, with_addends ? 26 : 25, 3, 0, 0, 72, 8, 0, 0, 1, 0);
	put_section(248, 5, with_addends ? 34 : 33, 3, 0, 0, 80, with_addends ? 44 : 43, 0, 0, 1, 0);

	/* Records the size of the image: the section headers end at 248 + 6 * 64. */
	image_length = 632;
}

/*
 * Builds an executable with two loadable segments and an extra segment of
 * an operating-system-specific type.
 *
 * Layout: header 0..63; three program headers at 64; .text bytes at 232 (16
 * bytes); .data bytes at 248 (8 bytes); .shstrtab bytes at 256 (23 bytes);
 * section headers at 280 (four of them).
 */
static void
build_executable(void)
{
	/* Writes the header: ET_EXEC (2), EM_X86_64, entry 0x4000e8, three segments, four sections. */
	put_elf_header(2, 62, 0x4000e8, 64, 280, 3, 4, 3);

	/* Writes the section names. */
	put_text(256, "\0.text\0.data\0.shstrtab", 23);

	/* Writes the text segment: PT_LOAD (1), PF_R | PF_X (5), the file's first 0xf8 bytes at 0x400000. */
	put_program_header(64, 1, 5, 0, 0x400000, 0xf8, 0xf8, 0x1000);

	/* Writes the data segment: PT_LOAD, PF_R | PF_W (6), 8 file bytes and 32 memory bytes at 0x4010f8. */
	put_program_header(64 + 56, 1, 6, 0xf8, 0x4010f8, 8, 0x20, 0x1000);

	/* Writes an extra segment of type 0x6474e551 with no contents, PF_R | PF_W, align 16. */
	put_program_header(64 + 112, 0x6474e551, 6, 0, 0, 0, 0, 16);

	/* Writes section header 1, .text: SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR, at 0x4000e8. */
	put_section(280, 1, 1, 1, 6, 0x4000e8, 232, 16, 0, 0, 16, 0);

	/* Writes section header 2, .data: SHT_PROGBITS, SHF_WRITE | SHF_ALLOC (3), at 0x4010f8. */
	put_section(280, 2, 7, 1, 3, 0x4010f8, 248, 8, 0, 0, 8, 0);

	/* Writes section header 3, .shstrtab. */
	put_section(280, 3, 13, 3, 0, 0, 256, 23, 0, 0, 1, 0);

	/* Records the size of the image: the section headers end at 280 + 4 * 64. */
	image_length = 536;
}

/*
 * Builds a shared object with an interpreter segment, a dynamic segment, a
 * dynamic symbol table of three symbols and a hash table.
 *
 * Layout: header 0..63; two program headers at 64; .interp bytes at 176
 * (11 bytes); .dynstr at 192 (26 bytes: "\0libc.so\0foo\0bar\0ztringzz"); .dynsym
 * at 224 (four symbols, 96 bytes); .hash at 320 (3 buckets, 4 chain
 * entries, 36 bytes); .dynamic at 360 (ten entries, 160 bytes); .shstrtab at
 * 520 (50 bytes); section headers at 576 (seven of them).
 *
 * The hash function of the generic ABI gives 0x6d5f for "foo", 0x6882 for
 * "bar" and 0x0b90470a for "ztringzz" (the last one needs the step that
 * folds the top four bits back in twice: after the seventh letter the top
 * nibble is 8, after the eighth it is 1, which is bit 28).  The
 * remainders modulo 3 are 0, 0 and 2: bucket 0 holds bar (symbol 2) whose
 * chain leads to foo (symbol 1), and bucket 2 holds ztringzz (symbol 3).
 */
static void
build_shared_object(void)
{
	size_t entry;

	/* Writes the header: ET_DYN (3), EM_X86_64, two segments, seven sections, names in section header 6. */
	put_elf_header(3, 62, 0, 64, 576, 2, 7, 6);

	/* Writes the interpreter path, the dynamic strings and the section names. */
	put_text(176, "/lib/ld.so", 11);
	put_text(192, "\0libc.so\0foo\0bar\0ztringzz", 26);
	put_text(520, "\0.interp\0.hash\0.dynsym\0.dynstr\0.dynamic\0.shstrtab", 50);

	/* Writes the interpreter segment: PT_INTERP (3), PF_R (4), 11 bytes at 176. */
	put_program_header(64, 3, 4, 176, 176, 11, 11, 1);

	/* Writes the dynamic segment: PT_DYNAMIC (2), PF_R | PF_W, 160 bytes at 360. */
	put_program_header(64 + 56, 2, 6, 360, 360, 160, 160, 8);

	/* Writes dynamic symbol 1, the undefined global foo (STB_GLOBAL STT_NOTYPE, 0x10). */
	put_symbol(224 + 24, 9, 0x10, 0, 0, 0, 0);

	/* Writes dynamic symbol 2, the global function bar (0x12), absolute (SHN_ABS), value 0x1234, size 8. */
	put_symbol(224 + 48, 13, 0x12, 0, 0xfff1, 0x1234, 8);

	/* Writes dynamic symbol 3, the undefined global ztringzz. */
	put_symbol(224 + 72, 17, 0x10, 0, 0, 0, 0);

	/* Writes the hash table: nbucket 3, nchain 4, bucket[0] = 2, bucket[2] = 3, chain[2] = 1. */
	put_u32(320, 3);
	put_u32(324, 4);
	put_u32(328, 2);
	put_u32(336, 3);
	put_u32(348, 1);

	/* Writes the dynamic entries, each a 64-bit tag and a 64-bit value: DT_NEEDED, DT_SONAME, DT_RPATH, DT_RUNPATH name strings. */
	entry = 360;
	put_u64(entry, 0, 1);
	put_u64(entry + 8, 0, 1);
	entry += 16;
	put_u64(entry, 0, 14);
	put_u64(entry + 8, 0, 9);
	entry += 16;
	put_u64(entry, 0, 15);
	put_u64(entry + 8, 0, 13);
	entry += 16;
	put_u64(entry, 0, 29);
	put_u64(entry + 8, 0, 17);

	/* Writes DT_HASH, DT_STRTAB and DT_SYMTAB with the addresses of the tables, DT_STRSZ and DT_SYMENT with sizes. */
	entry += 16;
	put_u64(entry, 0, 4);
	put_u64(entry + 8, 0, 320);
	entry += 16;
	put_u64(entry, 0, 5);
	put_u64(entry + 8, 0, 192);
	entry += 16;
	put_u64(entry, 0, 6);
	put_u64(entry + 8, 0, 224);
	entry += 16;
	put_u64(entry, 0, 10);
	put_u64(entry + 8, 0, 26);
	entry += 16;
	put_u64(entry, 0, 11);
	put_u64(entry + 8, 0, 24);

	/* Writes DT_NULL, which ends the section. */
	entry += 16;
	put_u64(entry, 0, 0);
	put_u64(entry + 8, 0, 0);

	/* Writes section header 1, .interp: SHT_PROGBITS, SHF_ALLOC (2). */
	put_section(576, 1, 1, 1, 2, 176, 176, 11, 0, 0, 1, 0);

	/* Writes section header 2, .hash: SHT_HASH (5), SHF_ALLOC, symbols in section header 3, entries of 4 bytes. */
	put_section(576, 2, 9, 5, 2, 320, 320, 36, 3, 0, 8, 4);

	/* Writes section header 3, .dynsym: SHT_DYNSYM (11), strings in section header 4, first global symbol 1. */
	put_section(576, 3, 15, 11, 2, 224, 224, 96, 4, 1, 8, 24);

	/* Writes section header 4, .dynstr: SHT_STRTAB. */
	put_section(576, 4, 23, 3, 2, 192, 192, 26, 0, 0, 1, 0);

	/* Writes section header 5, .dynamic: SHT_DYNAMIC (6), SHF_WRITE | SHF_ALLOC, strings in section header 4. */
	put_section(576, 5, 31, 6, 3, 360, 360, 160, 4, 0, 8, 16);

	/* Writes section header 6, .shstrtab. */
	put_section(576, 6, 40, 3, 0, 0, 520, 50, 0, 0, 1, 0);

	/* Records the size of the image: the section headers end at 576 + 7 * 64. */
	image_length = 1024;
}

/*
 * Reports the next value of the fuzz test's xorshift64* generator, its
 * high 32 bits.
 *
 * The state is kept as two 32-bit halves so the test needs no 64-bit
 * literal; the steps are those of Marsaglia's xorshift64*: x ^= x >> 12;
 * x ^= x << 25; x ^= x >> 27, then a multiplication.  The multiplication
 * is left out: the three shifts alone mix well enough for corrupting
 * bytes.
 */
static uint32_t
fuzz_next(void)
{
	uint64_t state;

	/* Joins the two halves into the 64-bit state. */
	state = (fuzz_state_high << 32) | fuzz_state_low;

	/* Mixes the state with the three xorshift steps. */
	state = state ^ (state >> 12);
	state = state ^ (state << 25);
	state = state ^ (state >> 27);

	/* Splits the state back into its halves. */
	fuzz_state_high = state >> 32;
	fuzz_state_low = state & 0xffffffffUL;

	/* Reports the high half. */
	return (uint32_t)fuzz_state_high;
}

/* Checks elfdump empty rel. */
static void
test_elfdump_empty_rel(void)
{
	static const char *const expected[] = {
		"header class=64 data=lsb version=1 type=REL machine=62 entry=0x0 flags=0x0 phnum=0 shnum=2 shstrndx=1",
		"section" " 1 .shstrtab type=STRTAB flags=0 addr=0x0 size=0xb align=1 link=0 info=0 entsize=0"
	};
	char output[OUTPUT_CAPACITY];
	int status;
	int index;

	/* Dumps the empty relocatable file with the default options. */
	build_empty_object();
	run_image("", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	check_lines(output, expected, 2);

	/* Selects only the header with -h. */
	run_image("-h", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK_STR(output, "header class=64 data=lsb version=1 type=REL machine=62 entry=0x0 flags=0x0 phnum=0 shnum=2 shstrndx=1\n");

	/* Refuses a call without arguments with the usage line and status 2. */
	run_command("", output, sizeof(output), &status);
	CHECK_I64(status, 2);
	CHECK_STR(output, "usage: elfdump [-h] [-S] [-s] [-r] [-l] [-d] [-x NAME] FILE\n");

	/* Refuses an unknown option with status 2. */
	run_image("-q", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 2);

	/* Refuses a file that does not exist with status 1. */
	run_command("/nonexistent-directory/zcc-elfdump-none", output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK_STR(output, "elfdump: cannot open /nonexistent-directory/zcc-elfdump-none\n");

	/* Refuses an empty file: there is no room for the ELF header. */
	run_image("", 0, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK_STR(output, "elfdump: bad ELF header\n");

	/* Refuses a file that is one byte short of the ELF header. */
	run_image("", 63, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK_STR(output, "elfdump: bad ELF header\n");

	/* Refuses a wrong byte in each of the four magic bytes. */
	for (index = 0; index < 4; index++) {
		build_empty_object();
		image_bytes[index] = 'X';
		run_image("", image_length, output, sizeof(output), &status);
		CHECK_I64(status, 1);
		CHECK_STR(output, "elfdump: bad magic\n");
	}

	/* Refuses the 32-bit class (ELFCLASS32 is 1). */
	build_empty_object();
	image_bytes[4] = 1;
	run_image("", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK_STR(output, "elfdump: bad class\n");

	/* Refuses the big-endian data encoding (ELFDATA2MSB is 2). */
	build_empty_object();
	image_bytes[5] = 2;
	run_image("", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK_STR(output, "elfdump: bad data encoding\n");

	/* Refuses a section header table that runs past the end of the file. */
	build_empty_object();
	run_image("", image_length - 1, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK_STR(output, "elfdump: bad section header table\n");
}

/* Checks elfdump sections symbols. */
static void
test_elfdump_sections_symbols(void)
{
	static const char *const expected[] = {
		"header class=64 data=lsb version=1 type=REL machine=62 entry=0x0 flags=0x0 phnum=0 shnum=5 shstrndx=4",
		"section" " 1 .text type=PROGBITS flags=AX addr=0x0 size=0x4 align=16 link=0 info=0 entsize=0",
		"section" " 2 .symtab type=SYMTAB flags=0 addr=0x0 size=0x60 align=8 link=3 info=3 entsize=24",
		"section" " 3 .strtab type=STRTAB flags=0 addr=0x0 size=0xa align=1 link=0 info=0 entsize=0",
		"section" " 4 .shstrtab type=STRTAB flags=0 addr=0x0 size=0x21 align=1 link=0 info=0 entsize=0",
		"symbol 0 \"\" value=0x0 size=0 bind=LOCAL type=NOTYPE vis=DEFAULT shndx=UNDEF",
		"symbol 1 \"a.c\" value=0x0 size=0 bind=LOCAL type=FILE vis=DEFAULT shndx=ABS",
		"symbol 2 \"\" value=0x0 size=0 bind=LOCAL type=SECTION vis=DEFAULT shndx=1",
		"symbol 3 \"main\" value=0x0 size=4 bind=GLOBAL type=FUNC vis=DEFAULT shndx=1"
	};
	char output[OUTPUT_CAPACITY];
	int status;

	/* Dumps the object with the default options. */
	build_object();
	run_image("", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	check_lines(output, expected, 9);

	/* Dumps only the symbols with -s: the four symbol lines. */
	run_image("-s", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK_STR(output, "symbol 0 \"\" value=0x0 size=0 bind=LOCAL type=NOTYPE vis=DEFAULT shndx=UNDEF\n"
	    "symbol 1 \"a.c\" value=0x0 size=0 bind=LOCAL type=FILE vis=DEFAULT shndx=ABS\n"
	    "symbol 2 \"\" value=0x0 size=0 bind=LOCAL type=SECTION vis=DEFAULT shndx=1\n"
	    "symbol 3 \"main\" value=0x0 size=4 bind=GLOBAL type=FUNC vis=DEFAULT shndx=1\n");

	/* Dumps the bytes of .text with -x: one line of four bytes, the first byte at offset 0. */
	run_image("-x .text", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK_STR(output, "hex .text 0000: 55 48 89 e5\n");

	/* Refuses a section name the file does not have. */
	run_image("-x .nothing", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK_STR(output, "elfdump: no section .nothing\n");

	/* Shows a weak binding and a hidden visibility: info 0x22 is STB_WEAK STT_FUNC, other 2 is STV_HIDDEN. */
	build_object();
	put_symbol(112 + 72, 5, 0x22, 2, 1, 0x10, 4);
	run_image("-s", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "symbol 3 \"main\" value=0x10 size=4 bind=WEAK type=FUNC vis=HIDDEN shndx=1\n") != NULL);

	/* Shows the common and an unknown binding and a type outside the table as hexadecimal numbers. */
	build_object();
	put_symbol(112 + 72, 5, 0xac, 0, 0xfff2, 0, 4);
	run_image("-s", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "symbol 3 \"main\" value=0x0 size=4 bind=0xa type=0xc vis=DEFAULT shndx=COMMON\n") != NULL);

	/* Refuses a symbol whose name offset is past the end of the string table. */
	build_object();
	put_symbol(112 + 72, 10, 0x12, 0, 1, 0, 4);
	run_image("-s", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK(strstr(output, "elfdump: bad symbol name\n") != NULL);

	/* Refuses a symbol whose section index is past the last section. */
	build_object();
	put_symbol(112 + 72, 5, 0x12, 0, 9, 0, 4);
	run_image("-s", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK(strstr(output, "elfdump: bad symbol section index\n") != NULL);

	/* Refuses a symbol table whose entry size is not 24. */
	build_object();
	put_u64(208 + 2 * SECTION_HEADER_SIZE + 56, 0, 16);
	run_image("-s", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK_STR(output, "elfdump: bad symbol table\n");
}

/* Checks elfdump rela. */
static void
test_elfdump_rela(void)
{
	char output[OUTPUT_CAPACITY];
	int status;

	/* Dumps x86-64 relocations: type 4 is R_X86_64_PLT32, type 2 is R_X86_64_PC32. */
	build_relocatable(62, 4, 2, 1);
	run_image("-r", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK_STR(output, "reloc .rela.text offset=0x1 type=R_X86_64_PLT32(4) symbol=\"printf\" addend=-4\n"
	    "reloc .rela.text offset=0x0 type=R_X86_64_PC32(2) symbol=\".text\" addend=16\n");

	/* Dumps AArch64 relocations: type 283 is R_AARCH64_CALL26, type 261 is R_AARCH64_PREL32. */
	build_relocatable(183, 283, 261, 1);
	run_image("-r", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK_STR(output, "reloc .rela.text offset=0x1 type=R_AARCH64_CALL26(283) symbol=\"printf\" addend=-4\n"
	    "reloc .rela.text offset=0x0 type=R_AARCH64_PREL32(261) symbol=\".text\" addend=16\n");

	/* Dumps RISC-V relocations: type 19 is R_RISCV_CALL_PLT, type 57 is R_RISCV_32_PCREL. */
	build_relocatable(243, 19, 57, 1);
	run_image("-r", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK_STR(output, "reloc .rela.text offset=0x1 type=R_RISCV_CALL_PLT(19) symbol=\"printf\" addend=-4\n"
	    "reloc .rela.text offset=0x0 type=R_RISCV_32_PCREL(57) symbol=\".text\" addend=16\n");

	/* Names a type no table has UNKNOWN, keeping its number. */
	build_relocatable(62, 9999, 2, 1);
	run_image("-r", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "reloc .rela.text offset=0x1 type=UNKNOWN(9999) symbol=\"printf\" addend=-4\n") != NULL);

	/* Keeps the whole 32 bits of the type: 70000 does not fit in 16 bits. */
	build_relocatable(62, 70000, 2, 1);
	run_image("-r", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "reloc .rela.text offset=0x1 type=UNKNOWN(70000) symbol=\"printf\" addend=-4\n") != NULL);

	/* Names the types of a machine the tool does not know UNKNOWN. */
	build_relocatable(3, 1, 2, 1);
	run_image("-r", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "reloc .rela.text offset=0x1 type=UNKNOWN(1) symbol=\"printf\" addend=-4\n") != NULL);

	/* Dumps relocations without addends (SHT_REL, 16-byte entries): no addend field. */
	build_relocatable(62, 4, 2, 0);
	run_image("-r", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK_STR(output, "reloc .rel.text offset=0x1 type=R_X86_64_PLT32(4) symbol=\"printf\"\n"
	    "reloc .rel.text offset=0x0 type=R_X86_64_PC32(2) symbol=\".text\"\n");

	/* Refuses a relocation whose symbol number is past the end of the symbol table. */
	build_relocatable(62, 4, 2, 1);
	put_u64(128 + 8, 7, 4);
	run_image("-r", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK(strstr(output, "elfdump: bad relocation symbol\n") != NULL);

	/* Refuses a relocation section whose entry size is not 24. */
	build_relocatable(62, 4, 2, 1);
	put_u64(248 + 2 * SECTION_HEADER_SIZE + 56, 0, 16);
	run_image("-r", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK_STR(output, "elfdump: bad relocation entry size\n");

	/* Refuses a relocation section that is not a whole number of entries. */
	build_relocatable(62, 4, 2, 1);
	put_u64(248 + 2 * SECTION_HEADER_SIZE + 32, 0, 47);
	run_image("-r", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK_STR(output, "elfdump: bad relocation section size\n");
}

/* Checks elfdump exec segments. */
static void
test_elfdump_exec_segments(void)
{
	static const char *const expected[] = {
		"header class=64 data=lsb version=1 type=EXEC machine=62 entry=0x4000e8 flags=0x0 phnum=3 shnum=4 shstrndx=3",
		"section" " 1 .text type=PROGBITS flags=AX addr=0x4000e8 size=0x10 align=16 link=0 info=0 entsize=0",
		"section" " 2 .data type=PROGBITS flags=WA addr=0x4010f8 size=0x8 align=8 link=0 info=0 entsize=0",
		"section" " 3 .shstrtab type=STRTAB flags=0 addr=0x0 size=0x17 align=1 link=0 info=0 entsize=0",
		"segment LOAD offset=0x0 vaddr=0x400000 paddr=0x400000 filesz=0xf8 memsz=0xf8 flags=RX align=0x1000",
		"segment LOAD offset=0xf8 vaddr=0x4010f8 paddr=0x4010f8 filesz=0x8 memsz=0x20 flags=RW align=0x1000",
		"segment 0x6474e551 offset=0x0 vaddr=0x0 paddr=0x0 filesz=0x0 memsz=0x0 flags=RW align=0x10"
	};
	char output[OUTPUT_CAPACITY];
	int status;

	/* Dumps the executable with the default options. */
	build_executable();
	run_image("", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	check_lines(output, expected, 7);

	/* Dumps the .data bytes: the section holds eight zero bytes. */
	run_image("-x .data", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK_STR(output, "hex .data 0000: 00 00 00 00 00 00 00 00\n");

	/* Shows a flag word of unknown bits after the letters of the known ones. */
	put_u32(64 + 4, 0x10000005);
	run_image("-l", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "memsz=0xf8 flags=RX+0x10000000 align=0x1000\n") != NULL);

	/* Refuses a program header table that runs past the end of the file. */
	build_executable();
	run_image("-l", 200, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK(strstr(output, "elfdump: bad ") != NULL);

	/* Refuses a program header table with no offset. */
	build_executable();
	put_u64(32, 0, 0);
	run_image("-l", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
}

/* Checks elfdump dynamic. */
static void
test_elfdump_dynamic(void)
{
	static const char *const expected[] = {
		"header class=64 data=lsb version=1 type=DYN machine=62 entry=0x0 flags=0x0 phnum=2 shnum=7 shstrndx=6",
		"section" " 1 .interp type=PROGBITS flags=A addr=0xb0 size=0xb align=1 link=0 info=0 entsize=0",
		"section" " 2 .hash type=HASH flags=A addr=0x140 size=0x24 align=8 link=3 info=0 entsize=4",
		"section" " 3 .dynsym type=DYNSYM flags=A addr=0xe0 size=0x60 align=8 link=4 info=1 entsize=24",
		"section" " 4 .dynstr type=STRTAB flags=A addr=0xc0 size=0x1a align=1 link=0 info=0 entsize=0",
		"section" " 5 .dynamic type=DYNAMIC flags=WA addr=0x168 size=0xa0 align=8 link=4 info=0 entsize=16",
		"section" " 6 .shstrtab type=STRTAB flags=0 addr=0x0 size=0x32 align=1 link=0 info=0 entsize=0",
		"dynsym 0 \"\" value=0x0 size=0 bind=LOCAL type=NOTYPE vis=DEFAULT shndx=UNDEF",
		"dynsym 1 \"foo\" value=0x0 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=UNDEF",
		"dynsym 2 \"bar\" value=0x1234 size=8 bind=GLOBAL type=FUNC vis=DEFAULT shndx=ABS",
		"dynsym 3 \"ztringzz\" value=0x0 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=UNDEF",
		"segment INTERP offset=0xb0 vaddr=0xb0 paddr=0xb0 filesz=0xb memsz=0xb flags=R align=0x1",
		"interp \"/lib/ld.so\"",
		"segment DYNAMIC offset=0x168 vaddr=0x168 paddr=0x168 filesz=0xa0 memsz=0xa0 flags=RW align=0x8",
		"dynamic NEEDED \"libc.so\"",
		"dynamic SONAME \"foo\"",
		"dynamic RPATH \"bar\"",
		"dynamic RUNPATH \"ztringzz\"",
		"dynamic HASH 0x140",
		"dynamic STRTAB 0xc0",
		"dynamic SYMTAB 0xe0",
		"dynamic STRSZ 0x1a",
		"dynamic SYMENT 0x18",
		"dynamic NULL 0x0",
		"hash nbucket=3 nchain=4"
	};
	char output[OUTPUT_CAPACITY];
	int status;

	/* Dumps the shared object with the default options, hash check included. */
	build_shared_object();
	run_image("", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	check_lines(output, expected, 25);

	/* Dumps only the dynamic section and the hash table with -d. */
	run_image("-d", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "dynamic NEEDED \"libc.so\"\n") == output);
	CHECK(strstr(output, "hash nbucket=3 nchain=4\n") != NULL);
	CHECK(strstr(output, "section ") == NULL);

	/* Refuses a hash table whose bucket leads to the wrong symbol: bar is no longer found. */
	build_shared_object();
	put_u32(328, 1);
	run_image("-d", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK(strstr(output, "elfdump: bad hash lookup\n") != NULL);

	/* Refuses a hash table with a chain entry that is not a symbol number. */
	build_shared_object();
	put_u32(344, 4);
	run_image("-d", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK(strstr(output, "elfdump: bad hash entry\n") != NULL);

	/* Refuses a hash table whose chain count differs from the number of dynamic symbols. */
	build_shared_object();
	put_u32(324, 3);
	run_image("-d", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK(strstr(output, "elfdump: bad hash") != NULL);

	/* Refuses a dynamic section with no DT_NULL entry: the last entry becomes DT_STRSZ. */
	build_shared_object();
	put_u64(360 + 144, 0, 10);
	run_image("-d", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK(strstr(output, "elfdump: bad dynamic terminator\n") != NULL);

	/* Refuses a library name whose offset is past the dynamic string table. */
	build_shared_object();
	put_u64(360 + 8, 0, 26);
	run_image("-d", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK(strstr(output, "elfdump: bad dynamic string\n") != NULL);

	/* Refuses an interpreter path that is not ended inside its segment. */
	build_shared_object();
	put_u64(64 + 32, 0, 10);
	run_image("-l", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 1);
	CHECK(strstr(output, "elfdump: bad interpreter path\n") != NULL);

	/* Reads a section count of 0 with a table present from the size field of section header 0. */
	build_shared_object();
	put_u16(60, 0);
	put_u64(576 + 32, 0, 7);
	run_image("-h", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "shnum=7 shstrndx=6\n") != NULL);

	/* Reads a name table index of 0xffff from the link field of section header 0. */
	build_shared_object();
	put_u16(62, 0xffff);
	put_u32(576 + 40, 6);
	run_image("-h", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "shnum=7 shstrndx=6\n") != NULL);

	/* Reads a program header count of 0xffff from the info field of section header 0. */
	build_shared_object();
	put_u16(56, 0xffff);
	put_u32(576 + 44, 2);
	run_image("-h", image_length, output, sizeof(output), &status);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "phnum=2 shnum=7 shstrndx=6\n") != NULL);
}

/* Checks elfdump fuzz. */
static void
test_elfdump_fuzz(void)
{
	char output[OUTPUT_CAPACITY];
	int status;
	int round;
	unsigned int changes;
	unsigned int change;
	unsigned int mode;
	size_t position;
	size_t length;
	uint32_t special;
	unsigned int reported;
	unsigned int accepted;
	unsigned int crashed;
	const char *last;
	const char *newline;

	/* Starts the generator from a fixed state so every run corrupts the same bytes. */
	fuzz_state_high = 0x2545f491UL;
	fuzz_state_low = 0x4f6cdd1dUL;

	/* Corrupts the shared object in a thousand different ways and runs the dump on each. */
	reported = 0;
	accepted = 0;
	crashed = 0;
	for (round = 0; round < 1000; round++) {
		/* Starts from the intact image. */
		build_shared_object();
		length = image_length;

		/* Chooses how to corrupt it: random bytes, a cut, or a huge 64-bit field. */
		mode = fuzz_next() % 3;
		if (mode == 0) {
			/* Overwrites one to four bytes with random values. */
			changes = 1 + fuzz_next() % 4;
			for (change = 0; change < changes; change++) {
				position = fuzz_next() % image_length;
				image_bytes[position] = (unsigned char)(fuzz_next() & 0xff);
			}
		} else if (mode == 1) {
			/* Cuts the file short at a random length. */
			length = fuzz_next() % image_length;
		} else {
			/* Writes a huge value over an 8-byte aligned field. */
			position = (fuzz_next() % (image_length / 8)) * 8;
			special = 0xffffffffUL;
			if ((fuzz_next() & 1) == 0)
				special = 0x7fffffffUL;
			put_u64(position, special, 0xffffffffUL);
		}

		/* Runs the dump on the damaged file. */
		run_image("-h -S -s -r -l -d -x .dynamic", length, output, sizeof(output), &status);

		/* Requires no sanitizer report: the tool must reject a bad field itself. */
		CHECK(strstr(output, "Sanitizer") == NULL);
		CHECK(strstr(output, "runtime error") == NULL);

		/* Requires status 0, or status 1 with a report that names the bad part. */
		if (status == 0) {
			accepted++;
		} else if (status == 1) {
			/* Finds the last line of the output, where the report stands. */
			last = output;
			newline = strchr(last, '\n');
			while (newline != NULL && newline[1] != '\0') {
				last = newline + 1;
				newline = strchr(last, '\n');
			}
			CHECK(strncmp(last, "elfdump: bad ", 13) == 0 || strncmp(last, "elfdump: no section", 19) == 0);
			reported++;
		} else {
			crashed++;
		}
	}

	/* Requires that no run ended any other way, and that both outcomes happened. */
	CHECK_U64(crashed, 0);
	CHECK(reported > 100);
	CHECK(accepted > 10);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_elfdump_empty_rel();
	test_elfdump_sections_symbols();
	test_elfdump_rela();
	test_elfdump_exec_segments();
	test_elfdump_dynamic();
	test_elfdump_fuzz();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_elfdump");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
