/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit and fuzz test for userland/base/common/fdt-read.c and
 * userland/base/lscpu/fdt-cpu.c.
 *
 * Builds an in-memory DTB (and optionally loads dtc-compiled DTBs passed on
 * the command line), checks path lookup, child traversal, property slicing,
 * #address-cells/#size-cells handling, CPU/cache decoding, explicit malformed
 * blobs (bad sizes, bad offsets, unterminated strings, depth 1000), and
 * 1,000 single-byte mutations under ASan and UBSan.
 */

#include "userland/base/common/fdt-read.h"
#include "userland/base/lscpu/lscpu.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FDT_MAGIC		0xd00dfeedU
#define FDT_TOKEN_BEGIN_NODE	1U
#define FDT_TOKEN_END_NODE	2U
#define FDT_TOKEN_PROP		3U
#define FDT_TOKEN_NOP		4U
#define FDT_TOKEN_END		9U

/* Scratch builder for synthesizing valid and intentionally malformed DTBs. */
struct dtb_builder {
	uint8_t data[65536];
	uint32_t struct_buf[16384];
	uint32_t struct_words;
	char strings[4096];
	uint32_t strings_len;
	uint32_t total_size;
};

static int failures;

static void check(int condition, const char *what);
static uint32_t be32_encode(uint32_t value);
static void put_be32(uint8_t *dst, uint32_t value);
static uint32_t add_string(struct dtb_builder *b, const char *name);
static void emit_word(struct dtb_builder *b, uint32_t word);
static void begin_node(struct dtb_builder *b, const char *name);
static void end_node(struct dtb_builder *b);
static void add_prop_bytes(struct dtb_builder *b, const char *name, const void *val, uint32_t len);
static void add_prop_u32(struct dtb_builder *b, const char *name, uint32_t value);
static void add_prop_reg4(struct dtb_builder *b, const char *name, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3);
static void add_prop_str(struct dtb_builder *b, const char *name, const char *str);
static uint32_t finalize_dtb(struct dtb_builder *b, uint32_t version, uint32_t last_comp);
static void test_arm_dtb(const uint8_t *blob, size_t size);
static void test_riscv_dtb(const uint8_t *blob, size_t size);
static void build_synthetic_arm_dtb(struct dtb_builder *b, uint32_t *size_out);
static void build_synthetic_riscv_dtb(struct dtb_builder *b, uint32_t *size_out);
static void test_malformed_blobs(void);
static void test_mutations(const uint8_t *seed_blob, size_t seed_size);
static int load_file(const char *path, uint8_t **data_out, size_t *size_out);

/* Records one test assertion failure. */
static void
check(
	int condition,
	const char *what)
{
	/* Prints a failure message and increments the global failure counter. */
	if (condition == 0) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* Converts a host uint32_t to big-endian wire representation. */
static uint32_t
be32_encode(
	uint32_t value)
{
	uint8_t bytes[4];
	uint32_t out;

	/* Encodes MSB first regardless of host endianness. */
	bytes[0] = (uint8_t)((value >> 24) & 0xffU);
	bytes[1] = (uint8_t)((value >> 16) & 0xffU);
	bytes[2] = (uint8_t)((value >> 8) & 0xffU);
	bytes[3] = (uint8_t)(value & 0xffU);
	memcpy(&out, bytes, 4U);
	return out;
}

/* Writes a 32-bit big-endian integer at dst. */
static void
put_be32(
	uint8_t *dst,
	uint32_t value)
{
	/* Stores MSB first. */
	dst[0] = (uint8_t)((value >> 24) & 0xffU);
	dst[1] = (uint8_t)((value >> 16) & 0xffU);
	dst[2] = (uint8_t)((value >> 8) & 0xffU);
	dst[3] = (uint8_t)(value & 0xffU);
}

/* Appends or reuses a property name in the strings block. */
static uint32_t
add_string(
	struct dtb_builder *b,
	const char *name)
{
	uint32_t pos;
	size_t len;

	/* Searches existing strings to avoid duplicates. */
	pos = 0U;
	while (pos < b->strings_len) {
		if (strcmp(b->strings + pos, name) == 0)
			return pos;
		pos += (uint32_t)strlen(b->strings + pos) + 1U;
	}

	len = strlen(name) + 1U;
	if (b->strings_len + len > sizeof(b->strings))
		abort();
	memcpy(b->strings + b->strings_len, name, len);
	pos = b->strings_len;
	b->strings_len += (uint32_t)len;
	return pos;
}

/* Emits one 32-bit big-endian token or cell word to struct_buf. */
static void
emit_word(
	struct dtb_builder *b,
	uint32_t word)
{
	/* Guards against overflowing the builder array. */
	if (b->struct_words >= sizeof(b->struct_buf) / sizeof(b->struct_buf[0]))
		abort();
	b->struct_buf[b->struct_words++] = be32_encode(word);
}

/* Emits an FDT_BEGIN_NODE token and NUL-padded node name. */
static void
begin_node(
	struct dtb_builder *b,
	const char *name)
{
	size_t len;
	size_t words;
	uint8_t *dst;

	/* Writes the begin-node tag and padded name. */
	emit_word(b, FDT_TOKEN_BEGIN_NODE);
	len = strlen(name) + 1U;
	words = (len + 3U) / 4U;
	if (b->struct_words + words > sizeof(b->struct_buf) / sizeof(b->struct_buf[0]))
		abort();
	dst = (uint8_t *)(b->struct_buf + b->struct_words);
	memset(dst, 0, words * 4U);
	memcpy(dst, name, len);
	b->struct_words += (uint32_t)words;
}

/* Emits an FDT_END_NODE token. */
static void
end_node(
	struct dtb_builder *b)
{
	/* Closes the innermost open node. */
	emit_word(b, FDT_TOKEN_END_NODE);
}

/* Emits an FDT_PROP token with an explicit byte payload. */
static void
add_prop_bytes(
	struct dtb_builder *b,
	const char *name,
	const void *val,
	uint32_t len)
{
	uint32_t name_off;
	uint32_t words;
	uint8_t *dst;

	/* Writes length, string offset, and 4-byte padded value. */
	name_off = add_string(b, name);
	emit_word(b, FDT_TOKEN_PROP);
	emit_word(b, len);
	emit_word(b, name_off);
	words = (len + 3U) / 4U;
	if (words > 0U) {
		if (b->struct_words + words > sizeof(b->struct_buf) / sizeof(b->struct_buf[0]))
			abort();
		dst = (uint8_t *)(b->struct_buf + b->struct_words);
		memset(dst, 0, words * 4U);
		if (len > 0U)
			memcpy(dst, val, len);
		b->struct_words += words;
	}
}

/* Emits a 1-cell big-endian uint32 property. */
static void
add_prop_u32(
	struct dtb_builder *b,
	const char *name,
	uint32_t value)
{
	uint8_t buf[4];

	/* Encodes and attaches the 4-byte property. */
	put_be32(buf, value);
	add_prop_bytes(b, name, buf, 4U);
}

/* Emits a 4-cell big-endian property. */
static void
add_prop_reg4(
	struct dtb_builder *b,
	const char *name,
	uint32_t w0,
	uint32_t w1,
	uint32_t w2,
	uint32_t w3)
{
	uint8_t buf[16];

	/* Encodes four 32-bit cells. */
	put_be32(buf, w0);
	put_be32(buf + 4U, w1);
	put_be32(buf + 8U, w2);
	put_be32(buf + 12U, w3);
	add_prop_bytes(b, name, buf, 16U);
}

/* Emits a NUL-terminated string property. */
static void
add_prop_str(
	struct dtb_builder *b,
	const char *name,
	const char *str)
{
	/* Includes the terminating NUL byte. */
	add_prop_bytes(b, name, str, (uint32_t)strlen(str) + 1U);
}

/* Assembles the header, memory reservation terminator, structure, and strings blocks. */
static uint32_t
finalize_dtb(
	struct dtb_builder *b,
	uint32_t version,
	uint32_t last_comp)
{
	uint32_t off_rsvmap;
	uint32_t off_struct;
	uint32_t size_struct;
	uint32_t off_strings;
	uint32_t total;

	/* Lays out the four sections sequentially after the 40-byte header. */
	off_rsvmap = 40U;
	off_struct = off_rsvmap + 16U;
	size_struct = b->struct_words * 4U;
	off_strings = off_struct + size_struct;
	total = off_strings + b->strings_len;
	if (total > sizeof(b->data))
		abort();

	memset(b->data, 0, total);
	put_be32(b->data + 0U, FDT_MAGIC);
	put_be32(b->data + 4U, total);
	put_be32(b->data + 8U, off_struct);
	put_be32(b->data + 12U, off_strings);
	put_be32(b->data + 16U, off_rsvmap);
	put_be32(b->data + 20U, version);
	put_be32(b->data + 24U, last_comp);
	put_be32(b->data + 28U, 0U);
	put_be32(b->data + 32U, b->strings_len);
	put_be32(b->data + 36U, size_struct);
	memcpy(b->data + off_struct, b->struct_buf, size_struct);
	memcpy(b->data + off_strings, b->strings, b->strings_len);
	b->total_size = total;
	return total;
}

/* Verifies fdt-read and fdt-cpu behavior against an ARM-style device tree. */
static void
test_arm_dtb(
	const uint8_t *blob,
	size_t size)
{
	struct fdt_read fdt;
	struct lscpu_identity identity;
	uint32_t root;
	uint32_t cpus;
	uint32_t mem;
	uint32_t addr_cells;
	uint32_t size_cells;
	const uint8_t *reg;
	uint32_t reg_len;
	uint64_t base;
	uint64_t span;
	int error;

	/* Opens the blob and checks root cells (#address-cells = 2, #size-cells = 2). */
	error = fdt_read_open(&fdt, blob, size);
	check(error == 0, "arm dtb opens");
	error = fdt_read_node_by_path(&fdt, "/", &root);
	check(error == 0, "arm dtb root path");
	error = fdt_read_cells(&fdt, root, &addr_cells, &size_cells);
	check(error == 0 && addr_cells == 2U && size_cells == 2U, "arm dtb 2/2 cells");

	/* Opens /memory via unit-address fallback and decodes the two memory banks. */
	error = fdt_read_node_by_path(&fdt, "/memory", &mem);
	check(error == 0, "arm dtb /memory path");
	error = fdt_read_property(&fdt, mem, "reg", &reg, &reg_len);
	check(error == 0 && reg_len == 32U, "arm dtb /memory reg length 32");
	error = fdt_read_cells_value(reg, addr_cells, &base);
	check(error == 0 && base == 0ULL, "arm dtb bank 0 base");
	error = fdt_read_cells_value(reg + 8U, size_cells, &span);
	check(error == 0 && span == 0x40000000ULL, "arm dtb bank 0 size");
	error = fdt_read_cells_value(reg + 16U, addr_cells, &base);
	check(error == 0 && base == 0x100000000ULL, "arm dtb bank 1 base");
	error = fdt_read_cells_value(reg + 24U, size_cells, &span);
	check(error == 0 && span == 0x80000000ULL, "arm dtb bank 1 size");

	/* Rejects nonexistent paths cleanly. */
	error = fdt_read_node_by_path(&fdt, "/cpus", &cpus);
	check(error == 0, "arm dtb /cpus path");
	error = fdt_read_node_by_path(&fdt, "/nonexistent", &mem);
	check(error == ENOENT, "arm dtb missing path ENOENT");

	/* Decodes Cortex-A76 model name and L1/L2 caches. */
	memset(&identity, 0, sizeof(identity));
	error = lscpu_fdt_decode(blob, size, &identity);
	check(error == 0, "arm dtb lscpu_fdt_decode");
	check((identity.known & LSCPU_KNOWN_MODEL_NAME) != 0U, "arm model known");
	check(strcmp(identity.model_name, "Cortex-A76") == 0, "arm model name Cortex-A76");
	check((identity.known & LSCPU_KNOWN_CACHES) != 0U, "arm caches known");
	check(identity.cache_count == 3U, "arm cache count L1d+L1i+L2");
	check(identity.caches[0].level == 1U && identity.caches[0].type == LSCPU_CACHE_DATA && identity.caches[0].sharing == 1U, "arm L1d");
	check(identity.caches[1].level == 1U && identity.caches[1].type == LSCPU_CACHE_INSTRUCTION && identity.caches[1].sharing == 1U, "arm L1i");
	check(identity.caches[2].level == 2U && identity.caches[2].type == LSCPU_CACHE_UNIFIED && identity.caches[2].sharing == 2U, "arm shared L2");
}

/* Verifies fdt-read and fdt-cpu behavior against a RISC-V-style device tree. */
static void
test_riscv_dtb(
	const uint8_t *blob,
	size_t size)
{
	struct fdt_read fdt;
	struct lscpu_identity identity;
	uint32_t root;
	uint32_t addr_cells;
	uint32_t size_cells;
	int error;

	/* Checks default cells (2 address, 1 size when omitted on root). */
	error = fdt_read_open(&fdt, blob, size);
	check(error == 0, "riscv dtb opens");
	error = fdt_read_node_by_path(&fdt, "/", &root);
	check(error == 0, "riscv dtb root");
	error = fdt_read_cells(&fdt, root, &addr_cells, &size_cells);
	check(error == 0 && addr_cells == 2U && size_cells == 1U, "riscv dtb default 2/1 cells");

	/* Decodes unknown compatible verbatim, ISA flags, and sv39 virtual width. */
	memset(&identity, 0, sizeof(identity));
	error = lscpu_fdt_decode(blob, size, &identity);
	check(error == 0, "riscv lscpu_fdt_decode");
	check((identity.known & LSCPU_KNOWN_MODEL_NAME) != 0U, "riscv model known");
	check(strcmp(identity.model_name, "sifive,u74-mc") == 0, "riscv model preserved");
	check((identity.known & LSCPU_KNOWN_ADDRESS_SIZES) != 0U, "riscv addr sizes known");
	check(identity.virtual_bits == 39U, "riscv sv39 virtual bits");
	check((identity.known & LSCPU_KNOWN_FLAGS) != 0U, "riscv flags known");
	check(strstr(identity.flags, "zicsr") != NULL, "riscv flag zicsr");
	check(strstr(identity.flags, "zifencei") != NULL, "riscv flag zifencei");
	check(strstr(identity.flags, "i") != NULL, "riscv flag i");
}

/* Builds a synthetic ARM DTB with 2/2 cells, 2 CPUs, L1/L2 caches, and 2 memory banks. */
static void
build_synthetic_arm_dtb(
	struct dtb_builder *b,
	uint32_t *size_out)
{
	uint8_t banks[32];
	static const char compat_a76[] = "arm,cortex-a76\0arm,armv8";

	memset(b, 0, sizeof(*b));
	begin_node(b, "");
	add_prop_u32(b, "#address-cells", 2U);
	add_prop_u32(b, "#size-cells", 2U);

	begin_node(b, "cpus");
	add_prop_u32(b, "#address-cells", 1U);
	add_prop_u32(b, "#size-cells", 0U);

	begin_node(b, "cpu@0");
	add_prop_str(b, "device_type", "cpu");
	add_prop_bytes(b, "compatible", compat_a76, (uint32_t)sizeof(compat_a76));
	add_prop_u32(b, "reg", 0U);
	add_prop_u32(b, "d-cache-size", 65536U);
	add_prop_u32(b, "d-cache-line-size", 64U);
	add_prop_u32(b, "d-cache-sets", 256U);
	add_prop_u32(b, "i-cache-size", 65536U);
	add_prop_u32(b, "i-cache-line-size", 64U);
	add_prop_u32(b, "i-cache-sets", 256U);
	add_prop_u32(b, "next-level-cache", 10U);
	end_node(b);

	begin_node(b, "cpu@1");
	add_prop_str(b, "device_type", "cpu");
	add_prop_bytes(b, "compatible", compat_a76, (uint32_t)sizeof(compat_a76));
	add_prop_u32(b, "reg", 1U);
	add_prop_u32(b, "d-cache-size", 65536U);
	add_prop_u32(b, "d-cache-line-size", 64U);
	add_prop_u32(b, "d-cache-sets", 256U);
	add_prop_u32(b, "i-cache-size", 65536U);
	add_prop_u32(b, "i-cache-line-size", 64U);
	add_prop_u32(b, "i-cache-sets", 256U);
	add_prop_u32(b, "next-level-cache", 10U);
	end_node(b);

	begin_node(b, "l2-cache0");
	add_prop_str(b, "compatible", "cache");
	add_prop_u32(b, "phandle", 10U);
	add_prop_u32(b, "cache-level", 2U);
	add_prop_bytes(b, "cache-unified", "", 0U);
	add_prop_u32(b, "cache-size", 524288U);
	add_prop_u32(b, "cache-line-size", 64U);
	add_prop_u32(b, "cache-sets", 1024U);
	end_node(b);

	end_node(b);

	begin_node(b, "memory@0");
	add_prop_str(b, "device_type", "memory");
	put_be32(banks + 0U, 0U);
	put_be32(banks + 4U, 0U);
	put_be32(banks + 8U, 0U);
	put_be32(banks + 12U, 0x40000000U);
	put_be32(banks + 16U, 1U);
	put_be32(banks + 20U, 0U);
	put_be32(banks + 24U, 0U);
	put_be32(banks + 28U, 0x80000000U);
	add_prop_bytes(b, "reg", banks, 32U);
	end_node(b);

	end_node(b);
	emit_word(b, FDT_TOKEN_END);

	*size_out = finalize_dtb(b, 17U, 16U);
}

/* Builds a synthetic RISC-V DTB with default 2/1 cells, ISA, extensions, and sv39. */
static void
build_synthetic_riscv_dtb(
	struct dtb_builder *b,
	uint32_t *size_out)
{
	static const char compat_u74[] = "sifive,u74-mc\0riscv";
	static const char exts[] = "i\0m\0a\0f\0d\0c\0zifencei";

	memset(b, 0, sizeof(*b));
	begin_node(b, "");

	begin_node(b, "cpus");
	begin_node(b, "cpu@0");
	add_prop_str(b, "device_type", "cpu");
	add_prop_bytes(b, "compatible", compat_u74, (uint32_t)sizeof(compat_u74));
	add_prop_str(b, "riscv,isa", "rv64imafdc_zicsr");
	add_prop_bytes(b, "riscv,isa-extensions", exts, (uint32_t)sizeof(exts));
	add_prop_str(b, "mmu-type", "riscv,sv39");
	end_node(b);
	end_node(b);

	begin_node(b, "soc");
	add_prop_u32(b, "#address-cells", 1U);
	add_prop_u32(b, "#size-cells", 1U);
	end_node(b);

	begin_node(b, "memory@80000000");
	add_prop_str(b, "device_type", "memory");
	add_prop_reg4(b, "reg", 0U, 0x80000000U, 0x40000000U, 0U);
	end_node(b);

	end_node(b);
	emit_word(b, FDT_TOKEN_END);

	*size_out = finalize_dtb(b, 17U, 16U);
}

/* Verifies that malformed blobs (sizes, offsets, strings, depth 1000) fail cleanly. */
static void
test_malformed_blobs(void)
{
	struct dtb_builder *b;
	struct fdt_read fdt;
	uint32_t off_strings;
	uint32_t size;
	uint32_t i;
	int error;

	b = calloc(1U, sizeof(*b));
	if (b == NULL)
		abort();

	/* Rejects truncated buffer, wrong magic, and size larger than buffer. */
	build_synthetic_arm_dtb(b, &size);
	check(fdt_read_open(&fdt, b->data, 20U) == EINVAL, "short buffer EINVAL");
	check(fdt_read_open(&fdt, b->data, size - 1U) == EINVAL, "totalsize > available EINVAL");

	b->data[0] = 0x00U;
	check(fdt_read_open(&fdt, b->data, size) == EINVAL, "bad magic EINVAL");
	build_synthetic_arm_dtb(b, &size);

	/* Rejects misaligned structure offset and out-of-range strings offset. */
	put_be32(b->data + 8U, 42U);
	check(fdt_read_open(&fdt, b->data, size) == EINVAL, "unaligned struct offset EINVAL");
	build_synthetic_arm_dtb(b, &size);
	put_be32(b->data + 12U, size + 4U);
	check(fdt_read_open(&fdt, b->data, size) == EINVAL, "strings past end EINVAL");

	/* Rejects an unterminated property name inside the strings block. */
	build_synthetic_arm_dtb(b, &size);
	for (i = 0U; i < b->strings_len; i++) {
		if (b->strings[i] == '\0')
			b->strings[i] = 'X';
	}
	off_strings = ((uint32_t)b->data[12] << 24) |
	    ((uint32_t)b->data[13] << 16) |
	    ((uint32_t)b->data[14] << 8) |
	    (uint32_t)b->data[15];
	memcpy(b->data + off_strings, b->strings, b->strings_len);
	error = fdt_read_open(&fdt, b->data, size);
	check(error == EINVAL, "unterminated string EINVAL");

	/* Rejects a tree nested 1,000 levels deep without crashing or overflowing. */
	memset(b, 0, sizeof(*b));
	for (i = 0U; i < 1000U; i++)
		begin_node(b, i == 0U ? "" : "n");
	for (i = 0U; i < 1000U; i++)
		end_node(b);
	emit_word(b, FDT_TOKEN_END);
	size = finalize_dtb(b, 17U, 16U);
	error = fdt_read_open(&fdt, b->data, size);
	check(error == ERANGE, "depth 1000 rejected with ERANGE");

	free(b);
}

/* Exercises 1,000 single-byte mutations under ASan and UBSan. */
static void
test_mutations(
	const uint8_t *seed_blob,
	size_t seed_size)
{
	uint8_t *mutated;
	struct fdt_read fdt;
	struct lscpu_identity identity;
	uint32_t root;
	uint32_t child;
	uint32_t addr_cells;
	uint32_t size_cells;
	const uint8_t *val;
	uint32_t len;
	uint32_t state;
	size_t i;
	size_t pos;
	uint8_t xor_val;

	mutated = malloc(seed_size);
	if (mutated == NULL)
		abort();

	/* Deterministic xorshift32 across 1,000 single-byte corruptions. */
	state = 0x12345678U;
	for (i = 0U; i < 1000U; i++) {
		memcpy(mutated, seed_blob, seed_size);
		state ^= state << 13;
		state ^= state >> 17;
		state ^= state << 5;
		pos = (size_t)(state % seed_size);
		xor_val = (uint8_t)(((state >> 8) & 0xffU) | 1U);
		mutated[pos] ^= xor_val;

		if (fdt_read_open(&fdt, mutated, seed_size) == 0) {
			if (fdt_read_node_by_path(&fdt, "/", &root) == 0) {
				(void)fdt_read_cells(&fdt, root, &addr_cells, &size_cells);
				child = FDT_READ_NO_NODE;
				(void)fdt_read_child(&fdt, root, child, &child);
				if (child != FDT_READ_NO_NODE)
					(void)fdt_read_property(&fdt, child, "reg", &val, &len);
			}
			memset(&identity, 0, sizeof(identity));
			(void)lscpu_fdt_decode(mutated, seed_size, &identity);
		}
	}

	free(mutated);
}

/* Reads an entire file into a malloc buffer. */
static int
load_file(
	const char *path,
	uint8_t **data_out,
	size_t *size_out)
{
	FILE *fp;
	long len;
	uint8_t *buf;

	/* Opens the DTB file generated by dtc when available. */
	fp = fopen(path, "rb");
	if (fp == NULL)
		return -1;
	if (fseek(fp, 0L, SEEK_END) != 0) {
		fclose(fp);
		return -1;
	}
	len = ftell(fp);
	if (len <= 0 || fseek(fp, 0L, SEEK_SET) != 0) {
		fclose(fp);
		return -1;
	}
	buf = malloc((size_t)len);
	if (buf == NULL || fread(buf, 1U, (size_t)len, fp) != (size_t)len) {
		free(buf);
		fclose(fp);
		return -1;
	}
	fclose(fp);
	*data_out = buf;
	*size_out = (size_t)len;
	return 0;
}

/*
 * Runs synthetic, optional dtc-compiled, malformed, and 1,000-mutation FDT tests.
 */
int
main(
	int argc,
	char **argv)
{
	struct dtb_builder *arm_builder;
	struct dtb_builder *riscv_builder;
	uint32_t arm_size;
	uint32_t riscv_size;
	uint8_t *dtc_blob;
	size_t dtc_size;

	arm_builder = calloc(1U, sizeof(*arm_builder));
	riscv_builder = calloc(1U, sizeof(*riscv_builder));
	if (arm_builder == NULL || riscv_builder == NULL)
		abort();

	build_synthetic_arm_dtb(arm_builder, &arm_size);
	build_synthetic_riscv_dtb(riscv_builder, &riscv_size);
	test_arm_dtb(arm_builder->data, arm_size);
	test_riscv_dtb(riscv_builder->data, riscv_size);
	test_malformed_blobs();
	test_mutations(arm_builder->data, arm_size);
	test_mutations(riscv_builder->data, riscv_size);

	if (argc >= 3) {
		if (load_file(argv[1], &dtc_blob, &dtc_size) == 0) {
			test_arm_dtb(dtc_blob, dtc_size);
			test_mutations(dtc_blob, dtc_size);
			free(dtc_blob);
		} else {
			failures++;
			fprintf(stderr, "FAIL: cannot load %s\n", argv[1]);
		}
		if (load_file(argv[2], &dtc_blob, &dtc_size) == 0) {
			test_riscv_dtb(dtc_blob, dtc_size);
			test_mutations(dtc_blob, dtc_size);
			free(dtc_blob);
		} else {
			failures++;
			fprintf(stderr, "FAIL: cannot load %s\n", argv[2]);
		}
	}

	free(arm_builder);
	free(riscv_builder);

	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
