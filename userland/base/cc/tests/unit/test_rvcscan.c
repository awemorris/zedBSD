/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of rvcscan, the scanner for compressed instructions.
 *
 * Objects are made by the as program from short sources, or laid out byte by
 * byte from the field positions of the generic ABI (for the cases as cannot
 * make: a compressed instruction, the RVC bit, a linked file's zero padding,
 * a missing symbol table, damage), and archives are written by the format of
 * ar.  The programs are run from ZCC_HOST_BIN.  The expected counts and
 * lines were worked out by hand from the instruction encodings: c.nop is
 * 0x0001, nop is 0x00000013, ret is 0x00008067, a zero half word is not a
 * four-byte instruction.
 *
 * Each case is a rule of the scanner: the counts, the padding of a linked
 * file, an instruction off a multiple of four, data that is only listed,
 * files without ELF contents, archives and damage.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"

/* The largest image or archive a test builds, in bytes. */
#define IMAGE_CAPACITY 4096

/* The largest output of a program the tests keep, in bytes. */
#define OUTPUT_CAPACITY 8192

/* The length of the paths the tests make. */
#define PATH_CAPACITY 512

/* The object type of a relocatable file and of an executable. */
#define TYPE_REL 1U
#define TYPE_EXEC 2U

/* The e_flags of the lp64d ABI, and the same with the RVC bit. */
#define FLAGS_LP64D 0x4U
#define FLAGS_LP64D_RVC 0x5U

/*
 * One symbol of a hand-made image: its value and name.  Every one is local,
 * without a type, and in the text section.
 */
struct test_symbol {
	uint64_t value;
	const char *name;
};

/*
 * What a hand-made image is built from: the bytes of the text section, the
 * fields of the headers, and the symbols.
 */
struct test_image {
	const unsigned char *text;
	size_t text_length;
	unsigned type;			/* TYPE_REL or TYPE_EXEC */
	uint32_t flags;			/* e_flags */
	uint64_t address;		/* sh_addr of the text */
	const struct test_symbol *symbols;
	size_t symbol_count;
	int no_symtab;			/* 1 leaves the symbol table out */
};

/* The bytes being built; each build fills it from the start. */
static unsigned char image_bytes[IMAGE_CAPACITY];

/* The directory the files of this run are written to; it lives for the run. */
static char work_directory[PATH_CAPACITY];

static void work_setup(void);
static void work_path(char *path, const char *name);
static void write_file(const char *path, const unsigned char *bytes, size_t length);
static void write_text(const char *path, const char *text);
static int run_program(const char *command, char *output);
static int assemble(const char *name, const char *source, char *object);
static int scan(const char *options, const char *path, char *output);
static void check_scan(const char *what, const char *options, const char *path, int status, const char *last, const char *const *lines);
static size_t build_image(const struct test_image *image);
static void put16(unsigned char *out, unsigned value);
static void put32(unsigned char *out, uint32_t value);
static void put64(unsigned char *out, uint64_t value);
static void put_section(unsigned char *out, uint32_t name, uint32_t type, uint64_t flags, uint64_t address, uint64_t offset, uint64_t size, uint32_t link, uint64_t entry_size);
static size_t add_member(unsigned char *archive, size_t length, const char *name, const unsigned char *data, size_t data_length);

/* The text of a passing hand-made image: two nops and a ret. */
static const unsigned char plain_text[] = {
	0x13, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00, 0x67, 0x80, 0x00, 0x00
};

/* The mapping symbol of instructions at the start of a relocatable section. */
static const struct test_symbol start_symbol[] = {
	{ 0, "$x" }
};

/*
 * Checks an object the assembler made: it passes, and its counts are right.
 */
static void
test_scan_passing_object(void)
{
	static const char *const none[] = { NULL };
	char object[PATH_CAPACITY];
	int status;

	/* Three instructions and one data word between them. */
	status = assemble("pass", "\tnop\n\tadd a0, a0, a1\n\t.word 5\n\tret\n", object);
	CHECK_I64(status, 0);
	check_scan("a passing object", "", object, 0, "rvcscan: PASS (1 files, 3 instructions, 4 data bytes, 0 padding bytes)", none);
}

/*
 * Checks that a half word of data between instructions, which could hide a compressed instruction, fails.
 */
static void
test_scan_half_word(void)
{
	static const char *const lines[] = {
		".text+0x4: the length of the data is not a multiple of four",
		".text+0x6: instructions do not start on a multiple of four",
		NULL
	};
	char object[PATH_CAPACITY];
	int status;

	/* The half word is data of two bytes, and the next instruction starts at 6. */
	status = assemble("half", "\tnop\n\t.half 0x0001\n\tnop\n", object);
	CHECK_I64(status, 0);
	check_scan("a half word in code", "", object, 1, "rvcscan: FAIL (1 files, 0 compressed, 0 fp, 2 misplaced)", lines);
}

/*
 * Checks that bytes written as data are not looked into, and that --list-data says where they are.
 */
static void
test_scan_list_data(void)
{
	static const char *const lines[] = { ".text+0x4: 4 bytes of data", NULL };
	static const char *const none[] = { NULL };
	char object[PATH_CAPACITY];
	char output[OUTPUT_CAPACITY];
	int status;

	/* Two compressed nops written as data: four bytes of $d, which pass. */
	status = assemble("listed", "\tnop\n\t.half 0x0001, 0x0001\n\tret\n", object);
	CHECK_I64(status, 0);
	check_scan("data listed", "--list-data", object, 0, "rvcscan: PASS (1 files, 2 instructions, 4 data bytes, 0 padding bytes)", lines);
	check_scan("data not listed", "", object, 0, "rvcscan: PASS (1 files, 2 instructions, 4 data bytes, 0 padding bytes)", none);
	status = scan("", object, output);
	CHECK_I64(status, 0);
	CHECK(strstr(output, "bytes of data") == NULL);
}

/*
 * Checks a compressed instruction under $x, the RVC bit and more failures than are written out.
 */
static void
test_scan_compressed(void)
{
	static const unsigned char mixed[] = { 0x01, 0x00, 0x13, 0x00, 0x00, 0x00, 0x01, 0x00 };
	static const unsigned char many[] = { 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00 };
	static const char *const mixed_lines[] = { ".text+0x0: compressed instruction", ".text+0x6: compressed instruction", NULL };
	static const char *const rvc_lines[] = { ": the e_flags have the RVC bit", NULL };
	static const char *const many_lines[] = { ".text+0x8: compressed instruction", ": 3 more failures", NULL };
	struct test_image image;
	char path[PATH_CAPACITY];
	char output[OUTPUT_CAPACITY];
	size_t length;
	int status;

	/* Two compressed instructions around a nop. */
	memset(&image, 0, sizeof(image));
	image.text = mixed;
	image.text_length = sizeof(mixed);
	image.type = TYPE_REL;
	image.flags = FLAGS_LP64D;
	image.symbols = start_symbol;
	image.symbol_count = 1;
	length = build_image(&image);
	work_path(path, "compressed.o");
	write_file(path, image_bytes, length);
	check_scan("compressed instructions", "", path, 1, "rvcscan: FAIL (1 files, 2 compressed, 0 fp, 0 misplaced)", mixed_lines);

	/* The RVC bit alone fails a file whose code is good. */
	image.text = plain_text;
	image.text_length = sizeof(plain_text);
	image.flags = FLAGS_LP64D_RVC;
	length = build_image(&image);
	work_path(path, "rvcbit.o");
	write_file(path, image_bytes, length);
	check_scan("the RVC bit", "", path, 1, "rvcscan: FAIL (1 files, 1 compressed, 0 fp, 0 misplaced)", rvc_lines);

	/* Eight failures: five are written, the rest counted. */
	image.text = many;
	image.text_length = sizeof(many);
	image.flags = FLAGS_LP64D;
	length = build_image(&image);
	work_path(path, "many.o");
	write_file(path, image_bytes, length);
	check_scan("many failures", "", path, 1, "rvcscan: FAIL (1 files, 8 compressed, 0 fp, 0 misplaced)", many_lines);
	status = scan("", path, output);
	CHECK_I64(status, 1);
	CHECK(strstr(output, ".text+0xa:") == NULL);
}

/*
 * Checks the fused multiply-add and square root instructions, which --allow-fp only counts.
 *
 * Values referenced: the RISC-V ISA manual, the F and D formats: R4 type
 * rs3[31:27] fmt[26:25] rs2[24:20] rs1[19:15] rm[14:12] rd[11:7] opcode, with
 * fa0 to fa3 as registers 10 to 13 and the dynamic rounding mode 7; MADD 0x43,
 * MSUB 0x47, NMSUB 0x4b, NMADD 0x4f; FSQRT.D has funct7 0101101 and rs2 0.
 */
static void
test_scan_fp(void)
{
	static const uint32_t words[] = {
		0x68c5f543UL,	/* fmadd.s fa0, fa1, fa2, fa3 */
		0x6ac5f547UL,	/* fmsub.d fa0, fa1, fa2, fa3 */
		0x68c5f54bUL,	/* fnmsub.s fa0, fa1, fa2, fa3 */
		0x6ac5f54fUL,	/* fnmadd.d fa0, fa1, fa2, fa3 */
		0x5a05f553UL,	/* fsqrt.d fa0, fa1 */
		0x02c5f553UL	/* fadd.d fa0, fa1, fa2: not one of them */
	};
	static const char *const lines[] = { ".text+0x0: fused multiply-add or square root", ".text+0x10: fused multiply-add or square root", NULL };
	static const char *const none[] = { NULL };
	static unsigned char text[sizeof(words)];
	struct test_image image;
	char path[PATH_CAPACITY];
	size_t length;
	size_t index;

	/* The words, least significant byte first. */
	for (index = 0; index < sizeof(words) / sizeof(words[0]); index++)
		put32(text + 4 * index, words[index]);
	memset(&image, 0, sizeof(image));
	image.text = text;
	image.text_length = sizeof(text);
	image.type = TYPE_REL;
	image.flags = FLAGS_LP64D;
	image.symbols = start_symbol;
	image.symbol_count = 1;
	length = build_image(&image);
	work_path(path, "fp.o");
	write_file(path, image_bytes, length);

	/* Five fail; with --allow-fp they are only counted. */
	check_scan("fused and square root", "", path, 1, "rvcscan: FAIL (1 files, 0 compressed, 5 fp, 0 misplaced)", lines);
	check_scan("fused and square root allowed", "--allow-fp", path, 0, "rvcscan: PASS (1 files, 6 instructions, 0 data bytes, 0 padding bytes)", none);
}

/*
 * Checks a file without a symbol table, alone and beside a failing one.
 */
static void
test_scan_no_symtab(void)
{
	static const unsigned char bad[] = { 0x01, 0x00, 0x01, 0x00 };
	static const char *const lines[] = { ": cannot be judged: no .symtab", NULL };
	struct test_image image;
	char path[PATH_CAPACITY];
	char failing[PATH_CAPACITY];
	char both[PATH_CAPACITY * 2];
	size_t length;

	/* Alone, the file cannot be judged. */
	memset(&image, 0, sizeof(image));
	image.text = plain_text;
	image.text_length = sizeof(plain_text);
	image.type = TYPE_REL;
	image.flags = FLAGS_LP64D;
	image.no_symtab = 1;
	length = build_image(&image);
	work_path(path, "stripped.o");
	write_file(path, image_bytes, length);
	check_scan("no symbol table", "", path, 2, "rvcscan: UNKNOWN (1 files without a symbol table)", lines);

	/* Beside a failing file the failure wins. */
	image.text = bad;
	image.text_length = sizeof(bad);
	image.no_symtab = 0;
	image.symbols = start_symbol;
	image.symbol_count = 1;
	length = build_image(&image);
	work_path(failing, "failing.o");
	write_file(failing, image_bytes, length);
	sprintf(both, "%s %s", path, failing);
	check_scan("no symbol table and a failure", "", both, 1, "rvcscan: FAIL (2 files, 2 compressed, 0 fp, 0 misplaced)", lines);
}

/*
 * Checks the zero padding of a linked file: skipped with --linked up to the next symbol or the end, a failure inside code.
 */
static void
test_scan_linked(void)
{
	static const unsigned char gap[] = {
		0x13, 0x00, 0x00, 0x00, 0x67, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x13, 0x00, 0x00, 0x00
	};
	static const unsigned char inside[] = { 0x13, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00 };
	static const unsigned char tail[] = { 0x13, 0x00, 0x00, 0x00, 0x00, 0x00 };
	static const struct test_symbol gap_symbols[] = { { 0x10000, "$x" }, { 0x10010, "$x" } };
	static const struct test_symbol one_symbol[] = { { 0x10000, "$x" } };
	static const char *const inside_lines[] = { ".text+0x4: compressed instruction", ".text+0x6: compressed instruction", NULL };
	static const char *const none[] = { NULL };
	struct test_image image;
	char path[PATH_CAPACITY];
	size_t length;

	/* Eight zero bytes between two inputs of a linked file. */
	memset(&image, 0, sizeof(image));
	image.text = gap;
	image.text_length = sizeof(gap);
	image.type = TYPE_EXEC;
	image.flags = FLAGS_LP64D;
	image.address = 0x10000;
	image.symbols = gap_symbols;
	image.symbol_count = 2;
	length = build_image(&image);
	work_path(path, "gap.elf");
	write_file(path, image_bytes, length);
	check_scan("padding with --linked", "--linked", path, 0, "rvcscan: PASS (1 files, 3 instructions, 0 data bytes, 8 padding bytes)", none);
	check_scan("padding without --linked", "", path, 1, "rvcscan: FAIL (1 files, 4 compressed, 0 fp, 0 misplaced)", none);

	/* Zeros followed by more instructions without a symbol are not padding. */
	image.text = inside;
	image.text_length = sizeof(inside);
	image.symbols = one_symbol;
	image.symbol_count = 1;
	length = build_image(&image);
	work_path(path, "inside.elf");
	write_file(path, image_bytes, length);
	check_scan("zeros inside code", "--linked", path, 1, "rvcscan: FAIL (1 files, 2 compressed, 0 fp, 0 misplaced)", inside_lines);

	/* Two zero bytes at the end are padding, and leave whole instructions. */
	image.text = tail;
	image.text_length = sizeof(tail);
	length = build_image(&image);
	work_path(path, "tail.elf");
	write_file(path, image_bytes, length);
	check_scan("padding at the end", "--linked", path, 0, "rvcscan: PASS (1 files, 1 instructions, 0 data bytes, 2 padding bytes)", none);
}

/*
 * Checks instructions of a linked file that two paddings of two bytes leave
 * off a multiple of four, although the length of the whole section is one.
 */
static void
test_scan_shifted(void)
{
	static const unsigned char text[] = {
		0x13, 0x00, 0x00, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00, 0x13, 0x00,
		0x00, 0x00, 0x00, 0x00
	};
	static const struct test_symbol symbols[] = { { 0x10000, "f" }, { 0x10006, "g" } };
	static const char *const linked_lines[] = { ".text+0x6: instruction does not begin on a multiple of four", NULL };
	static const char *const object_lines[] = { ".text+0x4: compressed instruction", ".text+0x12: compressed instruction", NULL };
	struct test_image image;
	char path[PATH_CAPACITY];
	size_t length;

	/* A nop, two zero bytes before g at 6, three nops from there and two zero bytes: no mapping symbol. */
	memset(&image, 0, sizeof(image));
	image.text = text;
	image.text_length = sizeof(text);
	image.type = TYPE_EXEC;
	image.flags = FLAGS_LP64D;
	image.address = 0x10000;
	image.symbols = symbols;
	image.symbol_count = 2;
	length = build_image(&image);
	work_path(path, "shifted.elf");
	write_file(path, image_bytes, length);

	/* With --linked the zeros are padding and g is off; without it they are compressed instructions, and the shift is theirs. */
	check_scan("shifted by padding", "--linked", path, 1, "rvcscan: FAIL (1 files, 0 compressed, 0 fp, 1 misplaced)", linked_lines);
	check_scan("shifted without --linked", "", path, 1, "rvcscan: FAIL (1 files, 2 compressed, 0 fp, 0 misplaced)", object_lines);
}

/*
 * Checks that a run that read no ELF file does not pass: an empty archive and one of text alone.
 */
static void
test_scan_no_elf(void)
{
	static const unsigned char notes[] = "not an object\n";
	static const char *const none[] = { NULL };
	static unsigned char archive[IMAGE_CAPACITY];
	char path[PATH_CAPACITY];
	size_t total;

	/* The magic alone. */
	memcpy(archive, "!<arch>\n", 8);
	work_path(path, "empty.a");
	write_file(path, archive, 8);
	check_scan("an empty archive", "", path, 2, "rvcscan: UNKNOWN (no ELF files)", none);

	/* A member that is not ELF. */
	total = add_member(archive, 8, "notes/", notes, sizeof(notes) - 1);
	work_path(path, "text.a");
	write_file(path, archive, total);
	check_scan("an archive of text", "", path, 2, "rvcscan: UNKNOWN (no ELF files)", none);
}

/*
 * Checks an archive: every ELF member, a long name, and a member that is not ELF.
 */
static void
test_scan_archive(void)
{
	static const unsigned char bad[] = { 0x01, 0x00, 0x01, 0x00 };
	static const char long_names[] = "a_member_with_a_long_name.o/\n";
	static const unsigned char notes[] = "not an object\n";
	static const char *const lines[] = {
		"(bad.o): .text+0x0: compressed instruction",
		"(a_member_with_a_long_name.o): .text+0x0: compressed instruction",
		NULL
	};
	static const char *const cut_lines[] = { "(bad.o): .text+0x0: compressed instruction", "broken archive", NULL };
	static unsigned char archive[IMAGE_CAPACITY * 4];
	static unsigned char failing[IMAGE_CAPACITY];
	struct test_image image;
	char path[PATH_CAPACITY];
	size_t length;
	size_t failing_length;
	size_t total;

	/* The archive's magic and the table of long names. */
	memcpy(archive, "!<arch>\n", 8);
	total = 8;
	total = add_member(archive, total, "//", (const unsigned char *)long_names, sizeof(long_names) - 1);

	/* A good member, an odd-sized member that is not ELF, and two failing ones. */
	memset(&image, 0, sizeof(image));
	image.text = plain_text;
	image.text_length = sizeof(plain_text);
	image.type = TYPE_REL;
	image.flags = FLAGS_LP64D;
	image.symbols = start_symbol;
	image.symbol_count = 1;
	length = build_image(&image);
	total = add_member(archive, total, "good.o/", image_bytes, length);
	total = add_member(archive, total, "notes/", notes, sizeof(notes) - 2);
	image.text = bad;
	image.text_length = sizeof(bad);
	failing_length = build_image(&image);
	memcpy(failing, image_bytes, failing_length);
	total = add_member(archive, total, "bad.o/", failing, failing_length);
	total = add_member(archive, total, "/0", failing, failing_length);
	work_path(path, "test.a");
	write_file(path, archive, total);
	check_scan("an archive", "", path, 1, "rvcscan: FAIL (3 files, 4 compressed, 0 fp, 0 misplaced)", lines);

	/* A truncated archive cannot be read. */
	write_file(path, archive, total - 30);
	check_scan("a cut archive", "", path, 1, "rvcscan: FAIL (2 files, 2 compressed, 0 fp, 0 misplaced)", cut_lines);
}

/*
 * Checks files that cannot be read: a cut ELF file, a bad section place, a text file, and a bad command line.
 */
static void
test_scan_damage(void)
{
	static const char *const none[] = { NULL };
	struct test_image image;
	char path[PATH_CAPACITY];
	char output[OUTPUT_CAPACITY];
	char command[PATH_CAPACITY];
	const char *bin;
	size_t length;
	int status;

	/* The same image cut short at several places. */
	memset(&image, 0, sizeof(image));
	image.text = plain_text;
	image.text_length = sizeof(plain_text);
	image.type = TYPE_REL;
	image.flags = FLAGS_LP64D;
	image.symbols = start_symbol;
	image.symbol_count = 1;
	length = build_image(&image);
	work_path(path, "cut.o");
	write_file(path, image_bytes, length / 2);
	status = scan("", path, output);
	CHECK_I64(status, 2);
	write_file(path, image_bytes, 40);
	status = scan("", path, output);
	CHECK_I64(status, 2);
	write_file(path, image_bytes, 0);
	status = scan("", path, output);
	CHECK_I64(status, 2);

	/* A text section that claims to lie past the end: its header is the second one. */
	length = build_image(&image);
	put64(image_bytes + (size_t)image_bytes[40] + ((size_t)image_bytes[41] << 8) + 64 + 24, 0xffffffffUL);
	write_file(path, image_bytes, length);
	status = scan("", path, output);
	CHECK_I64(status, 2);

	/* A file that is not ELF, and a file that does not exist. */
	write_text(path, "not an ELF file\n");
	check_scan("a text file", "", path, 2, "rvcscan: UNKNOWN (1 files could not be read)", none);
	work_path(path, "nosuch.o");
	check_scan("a missing file", "", path, 2, "rvcscan: UNKNOWN (1 files could not be read)", none);

	/* A command line without a file. */
	bin = getenv("ZCC_HOST_BIN");
	CHECK(bin != NULL);
	if (bin == NULL)
		return;
	sprintf(command, "%s/rvcscan --linked", bin);
	status = run_program(command, output);
	CHECK_I64(status, 2);
}

/* Makes the directory of this run under TMPDIR. */
static void
work_setup(void)
{
	const char *temporary;
	int status;

	/* A directory of this process's own. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	CHECK(strlen(temporary) + 64 < sizeof(work_directory));
	sprintf(work_directory, "%s/zcc-rvcscan-%lu", temporary, (unsigned long)getpid());
	status = mkdir(work_directory, 0777);
	CHECK(status == 0 || access(work_directory, W_OK) == 0);
}

/* Makes the path of a file of this run. */
static void
work_path(
	char *path,
	const char *name)
{
	/* The directory and the name. */
	CHECK(strlen(work_directory) + strlen(name) + 2 < PATH_CAPACITY);
	sprintf(path, "%s/%s", work_directory, name);
}

/* Writes length bytes to a file. */
static void
write_file(
	const char *path,
	const unsigned char *bytes,
	size_t length)
{
	FILE *stream;
	size_t written;

	/* Writes the file whole. */
	stream = fopen(path, "wb");
	CHECK(stream != NULL);
	if (stream == NULL)
		return;
	written = fwrite(bytes, 1, length, stream);
	CHECK_U64(written, length);
	fclose(stream);
}

/* Writes a text to a file. */
static void
write_text(
	const char *path,
	const char *text)
{
	/* The bytes of the string. */
	write_file(path, (const unsigned char *)text, strlen(text));
}

/* Runs a command with its two output streams captured: its exit status, or -1. */
static int
run_program(
	const char *command,
	char *output)
{
	char line[PATH_CAPACITY * 3];
	FILE *stream;
	size_t total;
	size_t received;
	int status;

	/* Joins the streams, so that a message is seen wherever it goes. */
	CHECK(strlen(command) + 8 < sizeof(line));
	sprintf(line, "%s 2>&1", command);
	output[0] = '\0';
	stream = popen(line, "r");
	CHECK(stream != NULL);
	if (stream == NULL)
		return -1;

	/* Reads everything, up to the capacity of the buffer. */
	total = 0;
	while (total < OUTPUT_CAPACITY - 1) {
		received = fread(output + total, 1, OUTPUT_CAPACITY - 1 - total, stream);
		if (received == 0)
			break;
		total += received;
	}
	output[total] = '\0';

	/* The exit status of the program. */
	status = pclose(stream);
	if (status == -1 || !WIFEXITED(status))
		return -1;

	/* Succeeded: the status. */
	return WEXITSTATUS(status);
}

/* Assembles a source for riscv64 with the as program: 0, or the status; object is the path of the result. */
static int
assemble(
	const char *name,
	const char *source,
	char *object)
{
	char source_path[PATH_CAPACITY];
	char file_name[64];
	char command[PATH_CAPACITY * 3];
	char output[OUTPUT_CAPACITY];
	const char *bin;
	int status;

	/* The source and the object lie in the run's directory. */
	sprintf(file_name, "%s.s", name);
	work_path(source_path, file_name);
	write_text(source_path, source);
	sprintf(file_name, "%s.o", name);
	work_path(object, file_name);

	/* Runs the assembler. */
	bin = getenv("ZCC_HOST_BIN");
	CHECK(bin != NULL);
	if (bin == NULL)
		return -1;
	sprintf(command, "%s/as --target riscv64 -o %s %s", bin, object, source_path);
	status = run_program(command, output);
	if (status != 0)
		printf("  as: %s", output);

	/* The status of the assembler. */
	return status;
}

/* Runs rvcscan with the options on the path (which may name two files): the exit status. */
static int
scan(
	const char *options,
	const char *path,
	char *output)
{
	char command[PATH_CAPACITY * 3];
	const char *bin;
	int status;

	/* Runs the scanner. */
	bin = getenv("ZCC_HOST_BIN");
	CHECK(bin != NULL);
	if (bin == NULL)
		return -1;
	sprintf(command, "%s/rvcscan %s %s", bin, options, path);
	status = run_program(command, output);

	/* The status of the scanner. */
	return status;
}

/* Scans a file and checks the status, the last line of the output and the lines that must be in it. */
static void
check_scan(
	const char *what,
	const char *options,
	const char *path,
	int status,
	const char *last,
	const char *const *lines)
{
	char output[OUTPUT_CAPACITY];
	char *end;
	char *line;
	size_t length;
	int found_status;
	int index;
	int different;

	/* The status of the run. */
	found_status = scan(options, path, output);
	if (found_status != status)
		printf("  %s: status %d: %s", what, found_status, output);
	CHECK_I64(found_status, status);

	/* Each line that must be there. */
	for (index = 0; lines[index] != NULL; index++) {
		if (strstr(output, lines[index]) == NULL)
			printf("  %s: missing \"%s\" in: %s", what, lines[index], output);
		CHECK(strstr(output, lines[index]) != NULL);
	}

	/* The last line, without its newline. */
	length = strlen(output);
	if (length != 0 && output[length - 1] == '\n')
		output[length - 1] = '\0';
	end = strrchr(output, '\n');
	line = output;
	if (end != NULL)
		line = end + 1;
	different = strcmp(line, last);
	if (different != 0)
		printf("  %s: last line \"%s\"\n", what, line);
	CHECK_STR(line, last);
}

/* Builds an ELF64 little-endian riscv64 image in image_bytes and returns its length. */
static size_t
build_image(
	const struct test_image *image)
{
	static const char section_names[] = "\0.text\0.symtab\0.strtab\0.shstrtab";
	unsigned char *headers;
	unsigned char *symbol;
	size_t text_offset;
	size_t symbol_offset;
	size_t strings_offset;
	size_t names_offset;
	size_t header_offset;
	size_t strings_length;
	size_t index;
	size_t count;

	memset(image_bytes, 0, sizeof(image_bytes));

	/* The text follows the file header, at a multiple of 8. */
	text_offset = 64;
	memcpy(image_bytes + text_offset, image->text, image->text_length);

	/* The symbols, the null one first, and their names. */
	symbol_offset = (text_offset + image->text_length + 7) & ~(size_t)7;
	strings_offset = symbol_offset + 24 * (image->symbol_count + 1);
	strings_length = 1;
	for (index = 0; index < image->symbol_count; index++) {
		symbol = image_bytes + symbol_offset + 24 * (index + 1);
		put32(symbol, (uint32_t)strings_length);
		symbol[4] = 0;
		put16(symbol + 6, 1);
		put64(symbol + 8, image->symbols[index].value);
		strcpy((char *)image_bytes + strings_offset + strings_length, image->symbols[index].name);
		strings_length += strlen(image->symbols[index].name) + 1;
	}

	/* The section names, then the section headers: null, .text, .symtab, .strtab, .shstrtab. */
	names_offset = strings_offset + strings_length;
	memcpy(image_bytes + names_offset, section_names, sizeof(section_names));
	header_offset = (names_offset + sizeof(section_names) + 7) & ~(size_t)7;
	headers = image_bytes + header_offset;
	count = 5;
	put_section(headers + 64, 1, 1, 0x6, image->address, text_offset, image->text_length, 0, 0);
	if (image->no_symtab == 0)
		put_section(headers + 128, 7, 2, 0, 0, symbol_offset, 24 * (image->symbol_count + 1), 3, 24);
	else
		put_section(headers + 128, 7, 1, 0, 0, symbol_offset, 0, 0, 0);
	put_section(headers + 192, 15, 3, 0, 0, strings_offset, strings_length, 0, 0);
	put_section(headers + 256, 23, 3, 0, 0, names_offset, sizeof(section_names), 0, 0);

	/* The file header. */
	memcpy(image_bytes, "\177ELF", 4);
	image_bytes[4] = 2;
	image_bytes[5] = 1;
	image_bytes[6] = 1;
	put16(image_bytes + 16, image->type);
	put16(image_bytes + 18, 243);
	put32(image_bytes + 20, 1);
	put64(image_bytes + 40, header_offset);
	put32(image_bytes + 48, image->flags);
	put16(image_bytes + 52, 64);
	put16(image_bytes + 58, 64);
	put16(image_bytes + 60, (unsigned)count);
	put16(image_bytes + 62, 4);

	/* Succeeded: the length of the image. */
	return header_offset + 64 * count;
}

/* Writes two bytes, least significant first. */
static void
put16(
	unsigned char *out,
	unsigned value)
{
	out[0] = (unsigned char)(value & 0xff);
	out[1] = (unsigned char)((value >> 8) & 0xff);
}

/* Writes four bytes, least significant first. */
static void
put32(
	unsigned char *out,
	uint32_t value)
{
	put16(out, (unsigned)(value & 0xffff));
	put16(out + 2, (unsigned)(value >> 16));
}

/* Writes eight bytes, least significant first. */
static void
put64(
	unsigned char *out,
	uint64_t value)
{
	put32(out, (uint32_t)(value & 0xffffffffUL));
	put32(out + 4, (uint32_t)(value >> 32));
}

/* Writes one section header. */
static void
put_section(
	unsigned char *out,
	uint32_t name,
	uint32_t type,
	uint64_t flags,
	uint64_t address,
	uint64_t offset,
	uint64_t size,
	uint32_t link,
	uint64_t entry_size)
{
	/* The fields of Elf64_Shdr. */
	put32(out, name);
	put32(out + 4, type);
	put64(out + 8, flags);
	put64(out + 16, address);
	put64(out + 24, offset);
	put64(out + 32, size);
	put32(out + 40, link);
	put64(out + 56, entry_size);
}

/* Appends one member to an archive of length bytes and returns its new length. */
static size_t
add_member(
	unsigned char *archive,
	size_t length,
	const char *name,
	const unsigned char *data,
	size_t data_length)
{
	char header[61];

	/* The header: name, date, owner, group, mode, size, end mark. */
	sprintf(header, "%-16s%-12s%-6s%-6s%-8s%-10lu`\n", name, "0", "0", "0", "644", (unsigned long)data_length);
	memcpy(archive + length, header, 60);
	length += 60;

	/* The contents, padded to an even length. */
	memcpy(archive + length, data, data_length);
	length += data_length;
	if ((data_length & 1) != 0) {
		archive[length] = '\n';
		length++;
	}

	/* The new length. */
	return length;
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* The files of the run go to their own directory. */
	work_setup();

	/* The tests, in the order of the scanner's rules. */
	test_scan_passing_object();
	test_scan_half_word();
	test_scan_list_data();
	test_scan_compressed();
	test_scan_fp();
	test_scan_no_symtab();
	test_scan_linked();
	test_scan_shifted();
	test_scan_archive();
	test_scan_no_elf();
	test_scan_damage();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rvcscan");
	return status;
}
