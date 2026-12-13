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
 * ILP32 ABI.  The relocation part is a skeleton: its scan, apply and PLT
 * entry are filled in together with the tests that need them.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ld/ld.h"
#include "tests/unit/lk_fake32.h"

ZC_STUB_STATIC static int fake32_scan(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static int fake32_apply(struct lk_ctx *ctx, struct lk_reloc_site *site);
ZC_STUB_STATIC static void fake32_write_plt_entry(unsigned char *entry, uint64_t entry_address, uint64_t got_slot_address);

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
 * The test target's relocation part: no relocation numbers are chosen yet.
 */
const struct lk_target_ops lk_fake32_ops = {
	&lk_fake32_target,
	fake32_scan,
	fake32_apply,
	0,
	fake32_write_plt_entry,
	0, 0, 0, 0, 0, 0, 0,
	0,
	0
};

/*
 * Records the needs of one relocation of the test target.
 */
ZC_STUB_STATIC static int
fake32_scan(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/*
 * Computes and writes the field of one relocation of the test target.
 */
ZC_STUB_STATIC static int
fake32_apply(
	struct lk_ctx *ctx,
	struct lk_reloc_site *site)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(site);

	ZC_STUB();
	return 0;
}

/*
 * Writes one PLT entry of the test target.
 */
ZC_STUB_STATIC static void
fake32_write_plt_entry(
	unsigned char *entry,
	uint64_t entry_address,
	uint64_t got_slot_address)
{
	ZC_UNUSED_PARAMETER(entry);
	ZC_UNUSED_PARAMETER(entry_address);
	ZC_UNUSED_PARAMETER(got_slot_address);

	ZC_STUB();
}
