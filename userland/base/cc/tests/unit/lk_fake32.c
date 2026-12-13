/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test target of the linker core's tests (see lk_fake32.h).
 *
 * The description is a 32-bit big-endian machine with the type sizes of an
 * ILP32 ABI.  Its relocation types (lk_fake32.h) are chosen to exercise the
 * linker core: absolute words of the pointer size, PC-relative words, a
 * 16-bit field, a field with only some bits written, GOT slot addresses and
 * thread-pointer offsets.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ld/ld.h"
#include "tests/unit/lk_fake32.h"

static int fake32_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
static int fake32_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
static void fake32_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);
static int fake32_store(struct lk_ctx *ctx, const struct lk_reloc_site *site, int64_t value, unsigned width);

/*
 * The test target's description.
 *
 * It borrows the PowerPC 32-bit machine number and enum value for the
 * object's machine; its name is its own.
 */
const struct zc_target lk_fake32_target = {
	ZC_ARCH_PPC32, "fake32",
	{ 1, 2, 4, 4, 8, 4, 4, 8, 8 },
	{ 1, 2, 4, 4, 8, 4, 4, 8, 8 },
	0, ZC_CT_INT, 1, ZC_FP_BINARY64, 16,
	ZC_EM_PPC, 0, 4096, 0x40400000, "/lib/ld.so",
	NULL,
	ZC_ELFCLASS32, 1, 0, ZC_CT_INT, 0, 0
};

/*
 * The test target's relocation part: no dynamic relocation numbers, an
 * 8-byte PLT entry.
 */
const struct lk_target_ops lk_fake32_ops = {
	&lk_fake32_target,
	fake32_scan,
	fake32_apply,
	8,
	fake32_write_plt_entry,
	0, 0, 0, 0, 0, 0, 0,
	0,
	0
};

/*
 * Records the needs of one relocation of the test target.
 */
static int
fake32_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	/* Only the GOT type needs something: a slot for its symbol. */
	switch (site->reloc->type) {
	case LK_FAKE32_R_NONE:
	case LK_FAKE32_R_ABS:
	case LK_FAKE32_R_PCREL32:
	case LK_FAKE32_R_TPOFF:
	case LK_FAKE32_R_ABS16:
	case LK_FAKE32_R_REL26:
		return 0;

	case LK_FAKE32_R_GOT:
		if (site->symbol == NULL)
			return lk_reloc_error(ctx, site, "a GOT relocation needs a symbol");
		lk_got_slot(ctx, site->symbol);
		return 0;
	}

	/* A type the test target does not have. */
	return lk_reloc_error(ctx, site, "unknown relocation type %lu", (unsigned long)site->reloc->type);
}

/*
 * Computes and writes the field of one relocation of the test target.
 */
static int
fake32_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	int64_t sum;
	uint64_t word;
	unsigned width;
	int status;

	/* S + A, which most types start from. */
	sum = (int64_t)site->value + site->reloc->addend;

	/* The type decides the field and the check. */
	switch (site->reloc->type) {
	case LK_FAKE32_R_NONE:
		return 0;

	case LK_FAKE32_R_ABS:
		width = ctx->target->size[ZC_CT_POINTER];
		return fake32_store(ctx, site, sum, width);

	case LK_FAKE32_R_PCREL32:
		status = lk_check_signed(ctx, site, sum - (int64_t)site->place, 32);
		if (status != 0)
			return -1;
		return fake32_store(ctx, site, sum - (int64_t)site->place, 4);

	case LK_FAKE32_R_ABS16:
		if (sum < 0)
			status = lk_check_signed(ctx, site, sum, 16);
		else
			status = lk_check_unsigned(ctx, site, (uint64_t)sum, 16);
		if (status != 0)
			return -1;
		return fake32_store(ctx, site, sum, 2);

	case LK_FAKE32_R_GOT:
		sum = (int64_t)lk_got_slot_address(ctx, lk_symbol_got_index(site->symbol)) + site->reloc->addend;
		width = ctx->target->size[ZC_CT_POINTER];
		return fake32_store(ctx, site, sum, width);

	case LK_FAKE32_R_TPOFF:
		sum = lk_tls_tp_offset(ctx, (uint64_t)sum);
		status = lk_check_signed(ctx, site, sum, 32);
		if (status != 0)
			return -1;
		return fake32_store(ctx, site, sum, 4);

	case LK_FAKE32_R_REL26:
		sum -= (int64_t)site->place;
		if ((sum & 3) != 0)
			return lk_reloc_error(ctx, site, "the displacement 0x%lx is not a multiple of 4", (unsigned long)sum);
		status = lk_check_signed(ctx, site, sum, 26);
		if (status != 0)
			return -1;
		word = zc_get_endian(site->bytes, 4, ctx->target->big_endian);
		word = (word & ~(uint64_t)0x03fffffcU) | ((uint64_t)sum & 0x03fffffcU);
		zc_put_endian(site->bytes, word, 4, ctx->target->big_endian);
		return 0;
	}

	/* The scan refused every other type. */
	return lk_reloc_error(ctx, site, "unknown relocation type %lu", (unsigned long)site->reloc->type);
}

/*
 * Writes the low width bytes of value at the relocation's place in the target's byte order.
 *
 * A 4-byte field takes a value from -2^31 up to 2^32 - 1 (an address or a signed difference).
 */
static int
fake32_store(
	struct lk_ctx *ctx,
	const struct lk_reloc_site *site,
	int64_t value,
	unsigned width)
{
	/* A word of 4 bytes holds an address or a signed number, so either range is accepted. */
	if (width == 4 && (value < -(int64_t)0x7fffffffL - 1 || value > (int64_t)0xffffffffL))
		return lk_reloc_error(ctx, site, "relocation of type %lu out of range: 0x%lx does not fit in 32 bits", (unsigned long)site->reloc->type, (unsigned long)value);

	/* The bytes, in the target's order. */
	zc_put_endian(site->bytes, (uint64_t)value, width, ctx->target->big_endian);
	return 0;
}

/*
 * Writes one PLT entry of the test target: the GOT slot's address, then the entry's own address, in big-endian words.
 */
static void
fake32_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	/* Two 4-byte words, so a test can see which address went where. */
	zc_put_endian(entry, got_slot_address, 4, 1);
	zc_put_endian(entry + 4, entry_address, 4, 1);
}
