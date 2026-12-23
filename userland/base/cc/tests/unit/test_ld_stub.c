/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the linker core's call stubs.
 *
 * A target that sets stub_size gets a PLT whose entries are call stubs of that size, written by its
 * write_call_stub with the link at hand, and branches that reach a symbol through lk_call_stub_address.
 * The test target here is the linker core's fake 32-bit big-endian target with a 16-byte stub (the
 * stub's own words: the address of its GOT slot, its own address, the address of the GOT's start, and a
 * marker) and a branch relocation that goes to the stub of a symbol bound at run time.
 *
 * One shared object is linked: .text is 32 bytes of 0xaa with four branches (the bits 2 to 25 of the
 * word are the displacement S + A - P, the other bits stay):
 *   +0   ext1       through the stub of ext1
 *   +4   ext2       through the stub of ext2
 *   +8   ext1       the same stub again
 *   +12  local      a hidden function at .text + 16, bound here: no stub
 * The layout by hand: the executable part starts on a new page, at 0x1000; the PLT is first with the
 * stubs of ext1 (0x1000) and ext2 (0x1010), 0x20 bytes, and .text follows at 0x1020, where local is at
 * 0x1030.  The slots of the stubs are the first two words of .got, in the order the branches ask for
 * them.  The branch words are (0xaaaaaaaa with bits 2 to 25 cleared, 0xa8000002) or the displacement's
 * bits 2 to 25: at 0x1020 to 0x1000, -0x20 gives 0x03ffffe0; at 0x1024 to 0x1010, -0x14 gives
 * 0x03ffffec; at 0x1028 to 0x1000, -0x28 gives 0x03ffffd8; at 0x102c to 0x1030, +4 gives 0x4.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"
#include "tests/unit/lk_fake32.h"

/* The most bytes of an output file or a dump these tests keep. */
#define FILE_MAX 0x8000U
#define TEXT_MAX 16384U

/* The size of one stub, and the word that ends it. */
#define STUB_SIZE	16U
#define STUB_MARKER	0x53545542UL

static int stub_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int stub_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void stub_write(const struct lk_ctx *ctx, unsigned char *stub, uint64_t stub_address, uint64_t got_slot_address);

/* The test target with a call stub: the fake target's part, with the stub's size and writer and its own branch. */
static const struct lk_target_ops stub_ops = {
	&lk_fake32_target,
	stub_scan,
	stub_apply,
	8,
	NULL,
	8, 6, 7, 1, 14, 35, 36,
	0,
	0,
	STUB_SIZE,
	stub_write,
	0
};

/* Records the need of a branch to a name found at run time: its call stub; the other types are the fake target's. */
static int
stub_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	/* Only the branch is the stub target's own. */
	if (site->reloc->type != LK_FAKE32_R_REL26)
		return lk_fake32_ops.scan(ctx, site);

	/* A name bound at run time is reached through its stub. */
	if (site->symbol != NULL && lk_symbol_is_dynamic(ctx, site->symbol) != 0)
		lk_plt_entry(ctx, site->symbol);
	return 0;
}

/* Writes a branch's displacement, to the symbol's stub when it has one. */
static int
stub_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int64_t sum;
	uint64_t word;
	int status;

	/* The other types are the fake target's. */
	if (site->reloc->type != LK_FAKE32_R_REL26)
		return lk_fake32_ops.apply(ctx, site);

	/* The stub of a symbol that has one, the symbol itself otherwise. */
	if (site->symbol != NULL && lk_has_plt_entry(site->symbol) != 0)
		sum = (int64_t)lk_call_stub_address(ctx, site->symbol) + site->reloc->addend;
	else
		sum = (int64_t)site->value + site->reloc->addend;
	sum -= (int64_t)site->place;
	status = lk_check_signed(ctx, site, sum, 26);
	if (status != 0)
		return -1;

	/* Bits 2 to 25, the other bits stay. */
	word = zc_get_endian(site->bytes, 4, 1);
	word = (word & ~(uint64_t)0x03fffffcU) | ((uint64_t)sum & 0x03fffffcU);
	zc_put_endian(site->bytes, word, 4, 1);
	return 0;
}

/* Writes a stub: the address of its slot, its own address, the address of the start of .got and the marker. */
static void
stub_write(
	const struct lk_ctx *ctx,
	unsigned char *stub,
	uint64_t stub_address,
	uint64_t got_slot_address)
{
	/* Four 4-byte big-endian words, so a test can see which address went where. */
	zc_put_endian(stub, got_slot_address, 4, 1);
	zc_put_endian(stub + 4, stub_address, 4, 1);
	zc_put_endian(stub + 8, lk_got_address(ctx), 4, 1);
	zc_put_endian(stub + 12, STUB_MARKER, 4, 1);
}

/* Writes value in size bytes big endian: the tests' own writer, independent of the linker's. */
static void
put(
	unsigned char *bytes,
	uint64_t value,
	unsigned size)
{
	unsigned index;

	/* The high byte first. */
	for (index = 0; index < size; index++)
		bytes[size - 1U - index] = (unsigned char)(value >> (8U * index));
}

/* Makes the test object (see the head of the file). */
static struct zc_obj *
make_object(void)
{
	struct zc_obj *object;
	struct zc_obj_section *section;
	struct zc_obj_symbol *symbol;
	uint32_t text;
	uint32_t ext1;
	uint32_t ext2;
	uint32_t local;
	unsigned position;

	/* .text, 32 bytes of 0xaa. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_ppc32);
	text = zc_obj_add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	section = zc_obj_section_at(object, text);
	section->size = 32;
	for (position = 0; position < 32; position++)
		zc_buf_putc(&section->data, 0xaa);

	/* Two names bound at run time and a hidden function bound here. */
	ext1 = zc_obj_add_symbol(object, "ext1", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0, 0);
	ext2 = zc_obj_add_symbol(object, "ext2", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_OBJ_UNDEF, 0, 0);
	local = zc_obj_add_symbol(object, "local", ZC_STB_GLOBAL, ZC_STT_FUNC, text, 16, 16);
	symbol = zc_obj_symbol_at(object, local);
	symbol->visibility = ZC_STV_HIDDEN;
	symbol->other = ZC_STV_HIDDEN;

	/* The branches. */
	zc_obj_add_reloc(object, text, 0, LK_FAKE32_R_REL26, ext1, 0);
	zc_obj_add_reloc(object, text, 4, LK_FAKE32_R_REL26, ext2, 0);
	zc_obj_add_reloc(object, text, 8, LK_FAKE32_R_REL26, ext1, 0);
	zc_obj_add_reloc(object, text, 12, LK_FAKE32_R_REL26, local, 0);
	return object;
}

/* Reads a whole file into bytes (FILE_MAX at most); returns its length, or 0. */
static size_t
read_file(
	const char *path,
	unsigned char *bytes)
{
	FILE *file;
	size_t length;

	/* The file, or nothing when it is not there. */
	file = fopen(path, "rb");
	if (file == NULL)
		return 0;
	length = fread(bytes, 1, FILE_MAX, file);
	fclose(file);
	return length;
}

/* Runs elfdump on a file and reads what it prints into text; returns its exit status or -1. */
static int
run_elfdump(
	const char *path,
	char *text,
	size_t size)
{
	const char *binary;
	char command[768];
	FILE *pipe_file;
	size_t length;
	int status;

	/* The directory of the host programs comes from the test runner. */
	text[0] = '\0';
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return -1;
	CHECK(strlen(binary) + strlen(path) + 64U < sizeof(command));
	sprintf(command, "'%s/elfdump' '%s' 2>&1", binary, path);
	pipe_file = popen(command, "r");
	CHECK(pipe_file != NULL);
	if (pipe_file == NULL)
		return -1;
	length = fread(text, 1, size - 1U, pipe_file);
	text[length] = '\0';
	status = pclose(pipe_file);
	return (status >> 8) & 0xff;
}

/* Reads the address and size of the section a dump line names; returns 0 when the line is not there. */
static int
section_of(
	const char *dump,
	const char *name,
	unsigned long *address,
	unsigned long *size)
{
	char pattern[64];
	const char *line;

	/* " name type=" starts the line; the address and the size follow the type and flags. */
	sprintf(pattern, " %s type=", name);
	line = strstr(dump, pattern);
	if (line == NULL)
		return 0;
	line = strstr(line, "addr=0x");
	if (line == NULL)
		return 0;
	return sscanf(line, "addr=0x%lx size=0x%lx", address, size) == 2;
}

/* Links the object into a shared object and checks the stubs, the branches and the sections. */
static void
test_link(void)
{
	struct zc_obj *object;
	struct zc_diag diag;
	struct lk_options options;
	struct lk_input input;
	FILE *log;
	char output[256];
	char text[TEXT_MAX];
	char dump[TEXT_MAX * 2];
	unsigned char bytes[FILE_MAX];
	unsigned char expected[48];
	unsigned long address;
	unsigned long size;
	unsigned long got;
	const char *directory;
	size_t length;
	int status;

	/* The link, with the diagnostics captured. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "ld", log);
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	CHECK(strlen(directory) + 40U < sizeof(output));
	sprintf(output, "%s/zcc-ldstub-%lu", directory, (unsigned long)getpid());
	object = make_object();
	lk_options_init(&options, &zc_target_ppc32);
	options.kind = LK_OUTPUT_SHARED;
	options.output = output;
	options.soname = "libs.so";
	options.ops = &stub_ops;
	memset(&input, 0, sizeof(input));
	input.object = object;
	input.name = "in-memory.o";
	status = lk_link(&options, &input, 1, &diag);
	CHECK_I64(status, 0);
	fflush(log);
	rewind(log);
	length = fread(text, 1, sizeof(text) - 1U, log);
	text[length] = '\0';
	CHECK_STR(text, "");
	zc_obj_free(object);
	free(object);
	length = read_file(output, bytes);
	CHECK(length > 0x1040U);
	if (length <= 0x1040U) {
		remove(output);
		fclose(log);
		return;
	}

	/* The sections: .plt holds two stubs at 0x1000, .text follows, and .got holds the two slots. */
	status = run_elfdump(output, dump, sizeof(dump));
	CHECK_I64(status, 0);
	CHECK(section_of(dump, ".plt", &address, &size) != 0);
	CHECK_U64(address, 0x1000);
	CHECK_U64(size, 2U * STUB_SIZE);
	CHECK(section_of(dump, ".text", &address, &size) != 0);
	CHECK_U64(address, 0x1020);
	CHECK(section_of(dump, ".got", &got, &size) != 0);
	CHECK_U64(size, 8);
	CHECK(got >= 0x2000U);
	if (got < 0x2000U || got + 8U > length) {
		remove(output);
		fclose(log);
		return;
	}

	/* The stubs: the slot of the symbol (the slots are in the order the branches asked), the stub's own address, the start of .got and the marker. */
	memset(expected, 0, sizeof(expected));
	put(expected, got, 4);
	put(expected + 4, 0x1000U, 4);
	put(expected + 8, got, 4);
	put(expected + 12, STUB_MARKER, 4);
	put(expected + 16, got + 4U, 4);
	put(expected + 20, 0x1010U, 4);
	put(expected + 24, got, 4);
	put(expected + 28, STUB_MARKER, 4);
	CHECK_MEM(bytes + 0x1000, expected, 2U * STUB_SIZE);

	/* The branches: the displacements to the stubs (the same stub for the two branches to ext1) and to the local function, the other bits of each word and the rest of .text unchanged. */
	memset(expected, 0xaa, 32);
	put(expected, 0xabffffe2UL, 4);
	put(expected + 4, 0xabffffeeUL, 4);
	put(expected + 8, 0xabffffdaUL, 4);
	put(expected + 12, 0xa8000006UL, 4);
	CHECK_MEM(bytes + 0x1020, expected, 32);

	/* The jump-slot relocations are two, one for each stub's slot, type 7 (the number of lk_fake32_ops), naming the symbol of each. */
	sprintf((char *)expected, "reloc .rela.plt offset=0x%lx type=", got);
	CHECK(strstr(dump, (char *)expected) != NULL);
	sprintf((char *)expected, "reloc .rela.plt offset=0x%lx type=", got + 4UL);
	CHECK(strstr(dump, (char *)expected) != NULL);
	CHECK(strstr(dump, "(7) symbol=\"ext1\"") != NULL);
	CHECK(strstr(dump, "(7) symbol=\"ext2\"") != NULL);
	remove(output);
	fclose(log);
}

/* Tells the entry size a target with and without call stubs has. */
static void
test_entry_size(void)
{
	struct lk_ctx ctx;
	struct lk_target_ops plain;

	/* A target without stubs lays out plt_entry_size bytes, one with stubs its stub_size. */
	memset(&ctx, 0, sizeof(ctx));
	plain = stub_ops;
	plain.stub_size = 0;
	plain.write_call_stub = NULL;
	ctx.ops = &plain;
	CHECK_U64(lk_plt_entry_size(&ctx), 8);
	ctx.ops = &stub_ops;
	CHECK_U64(lk_plt_entry_size(&ctx), STUB_SIZE);

	/* The real targets: the call stub is opt-in, and every existing target keeps its entry size. */
	CHECK_U64(lk_fake32_ops.stub_size, 0);
	CHECK(lk_fake32_ops.write_call_stub == NULL);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_entry_size();
	test_link();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_stub");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
