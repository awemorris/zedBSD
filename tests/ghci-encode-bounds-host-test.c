/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the bounds the GHCI command encoders and the address
 * allocator keep (src/drivers/gpu/ghci/cmd.c, range.c): a compute
 * workgroup within the 10-bit fields and the 256 invocations a hardware
 * group runs, the 4-byte addresses of a buffer copy, an index buffer on
 * its index size, a vertex stride within 4095, a transfer's corner and
 * extent within the 16-bit fields, and no run of the allocator past the
 * 32-bit addresses it records.  An encoder that cannot carry a value
 * writes nothing (0 dwords) instead of a cut-down packet.
 *
 * cc -std=c11 -Wall -Wextra -Werror -Iinclude -Isrc tests/ghci-encode-bounds-host-test.c \
 *    src/drivers/gpu/ghci/cmd.c src/drivers/gpu/ghci/range.c -o <out> && <out>
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "drivers/gpu/ghci/ghci-cmd.h"
#include "drivers/gpu/ghci/ghci-words.h"
#include "uapi/errno.h"

/* Room for any one packet. */
#define PACKET_WORDS 64U

/* The runs the allocator's table holds in the checks. */
#define RANGE_RUNS 8U

/* How many checks failed and ran. */
static int failures;
static int checks;

static void expect(const char *name, uint64_t got, uint64_t want);
static int pso_with_group(uint32_t x, uint32_t y, uint32_t z);
static void check_pso(void);
static void check_copy_buffer(void);
static void check_index_buffer(void);
static void check_vertex_buffers(void);
static void check_copy_image(void);
static void check_range(void);

/* Counts a check, and reports one whose value is not the one wanted. */
static void
expect(
	const char *name,
	uint64_t got,
	uint64_t want)
{
	checks++;

	/* A value other than the one wanted. */
	if (got != want) {
		printf("FAIL %s: got %llu, want %llu\n", name, (unsigned long long)got, (unsigned long long)want);
		failures++;
	}
}

/* Encodes a compute pipeline state with the workgroup x, y, z; returns the encoder's error. */
static int
pso_with_group(
	uint32_t x,
	uint32_t y,
	uint32_t z)
{
	struct ghci_pso pso;
	uint8_t record[GHCI_PSO_BYTES];
	int error;

	/* A compute state that is otherwise empty. */
	memset(&pso, 0, sizeof(pso));
	pso.cs_code = 0x10000U;
	pso.regs_cs = 1U;
	pso.local_size[0] = x;
	pso.local_size[1] = y;
	pso.local_size[2] = z;

	/* The record. */
	error = ghci_pso_encode(record, &pso);
	return error;
}

/* The workgroup's fields and its invocations. */
static void
check_pso(void)
{
	int error;

	/* A workgroup a hardware group runs. */
	error = pso_with_group(1U, 1U, 1U);
	expect("pso: a workgroup of one", (uint64_t)error, 0U);
	error = pso_with_group(16U, 16U, 1U);
	expect("pso: a workgroup of 256", (uint64_t)error, 0U);
	error = pso_with_group(4U, 4U, 16U);
	expect("pso: a workgroup of 256 in depth", (uint64_t)error, 0U);

	/* An x the 10-bit field does not hold. */
	error = pso_with_group(1024U, 1U, 1U);
	expect("pso: x of 1024", (uint64_t)error, (uint64_t)EINVAL);

	/* More invocations than a hardware group runs. */
	error = pso_with_group(32U, 16U, 1U);
	expect("pso: a workgroup of 512", (uint64_t)error, (uint64_t)EINVAL);
	error = pso_with_group(257U, 1U, 1U);
	expect("pso: a workgroup of 257", (uint64_t)error, (uint64_t)EINVAL);
}

/* The addresses of a buffer copy. */
static void
check_copy_buffer(void)
{
	uint32_t words[PACKET_WORDS];
	uint32_t dwords;

	/* Both addresses on four bytes. */
	dwords = ghci_cmd_copy_buffer(words, 0x1000U, 0x2000U, 64U, 0U, 0U);
	expect("copy buffer: aligned", dwords, GHCI_DW_COPY_BUFFER);

	/* A destination or a source off four bytes. */
	dwords = ghci_cmd_copy_buffer(words, 0x1000U, 0x2002U, 64U, 0U, 0U);
	expect("copy buffer: destination off a word", dwords, 0U);
	dwords = ghci_cmd_copy_buffer(words, 0x1001U, 0x2000U, 64U, 0U, 0U);
	expect("copy buffer: source off a word", dwords, 0U);

	/* A fill reads no source. */
	dwords = ghci_cmd_copy_buffer(words, 0x1001U, 0x2000U, 64U, GHCI_COPY_FILL_PATTERN, 0xA5A5A5A5U);
	expect("copy buffer: a fill with any source", dwords, GHCI_DW_COPY_BUFFER);
}

/* An index buffer on its index size. */
static void
check_index_buffer(void)
{
	uint32_t words[PACKET_WORDS];
	uint32_t dwords;

	/* 32-bit indices on four bytes, 16-bit ones on two. */
	dwords = ghci_cmd_bind_index_buffer(words, 0x5000U, 1U);
	expect("index buffer: 32-bit on a word", dwords, 4U);
	dwords = ghci_cmd_bind_index_buffer(words, 0x5002U, 0U);
	expect("index buffer: 16-bit on two bytes", dwords, 4U);

	/* Off the index size. */
	dwords = ghci_cmd_bind_index_buffer(words, 0x5002U, 1U);
	expect("index buffer: 32-bit off a word", dwords, 0U);
	dwords = ghci_cmd_bind_index_buffer(words, 0x5001U, 0U);
	expect("index buffer: 16-bit off two bytes", dwords, 0U);
}

/* A vertex stride within 4095, or the pipeline state's. */
static void
check_vertex_buffers(void)
{
	struct ghci_vertex_binding binding;
	uint32_t words[PACKET_WORDS];
	uint32_t dwords;

	/* The largest stride. */
	memset(&binding, 0, sizeof(binding));
	binding.va = 0x1000U;
	binding.bytes = 0x100U;
	binding.stride = 4095U;
	dwords = ghci_cmd_bind_vertex_buffers(words, 0U, 1U, &binding);
	expect("vertex buffers: a stride of 4095", dwords, 6U);

	/* The pipeline state's. */
	binding.stride = GHCI_STRIDE_FROM_PSO;
	dwords = ghci_cmd_bind_vertex_buffers(words, 0U, 1U, &binding);
	expect("vertex buffers: the pipeline state's stride", dwords, 6U);

	/* One past what the command carries. */
	binding.stride = 4096U;
	dwords = ghci_cmd_bind_vertex_buffers(words, 0U, 1U, &binding);
	expect("vertex buffers: a stride of 4096", dwords, 0U);
}

/* A transfer's corner and extent within the 16-bit fields. */
static void
check_copy_image(void)
{
	struct ghci_transfer transfer;
	uint32_t words[PACKET_WORDS];
	uint32_t dwords;

	/* The largest corner and extent. */
	memset(&transfer, 0, sizeof(transfer));
	transfer.src.va = 0x10000U;
	transfer.src.pitch = 256U;
	transfer.dst.va = 0x20000U;
	transfer.dst.pitch = 256U;
	transfer.src.x = 0xFFFFU;
	transfer.dst.y = 0xFFFFU;
	transfer.width = 1U;
	transfer.height = 1U;
	dwords = ghci_cmd_copy_image(words, &transfer);
	expect("copy image: corners of 65535", dwords != 0U, 1U);

	/* A corner or an extent past 16 bits. */
	transfer.src.x = 0x10000U;
	dwords = ghci_cmd_copy_image(words, &transfer);
	expect("copy image: a corner of 65536", dwords, 0U);
	transfer.src.x = 0U;
	transfer.width = 0x10000U;
	dwords = ghci_cmd_copy_image(words, &transfer);
	expect("copy image: a width of 65536", dwords, 0U);
}

/* The allocator over a range past 4 GiB keeps its runs within 32 bits. */
static void
check_range(void)
{
	struct ghci_range_extent extents[RANGE_RUNS];
	struct ghci_range_map map;
	uint32_t address;
	int error;

	/* A range of 8 GiB: a run below 4 GiB, then one that would cross it. */
	ghci_range_init(&map, 0U, 8ULL << 30, extents, RANGE_RUNS);
	error = ghci_range_alloc(&map, 0xF0000000U, 0x1000U, &address);
	expect("range: a run below 4 GiB", (uint64_t)error, 0U);
	expect("range: the run at 0", address, 0U);
	error = ghci_range_alloc(&map, 0x20000000U, 0x1000U, &address);
	expect("range: no run across 4 GiB", (uint64_t)error, (uint64_t)ENOMEM);

	/* A run that still fits below 4 GiB. */
	error = ghci_range_alloc(&map, 0x10000000U, 0x1000U, &address);
	expect("range: the last run below 4 GiB", (uint64_t)error, 0U);
	expect("range: the run after the first", address, 0xF0000000U);
}

/* Runs the checks and reports the count. */
int
main(void)
{
	/* Each encoder's bounds, and the allocator's. */
	check_pso();
	check_copy_buffer();
	check_index_buffer();
	check_vertex_buffers();
	check_copy_image();
	check_range();

	/* The report. */
	printf("ghci-encode-bounds-host-test: %d passed, %d failed\n", checks - failures, failures);
	if (failures != 0)
		return 1;
	return 0;
}
