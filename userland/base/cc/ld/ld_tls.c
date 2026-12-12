/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The TLS segment and the thread-pointer and module offsets of TLS
 * symbols, for variant II (x86_64, below the thread pointer) and variant I
 * (arm64 and riscv64, above it).
 *
 * Procedure referenced: [TLS] 0.21, 3.4 "Thread-Local Storage Access Models" and the
 * variant figures of 3.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

ZC_STUB_STATIC static int tls_variant_one(const struct zc_target *target);
ZC_STUB_STATIC static uint64_t tls_gap(const struct zc_target *target);

/*
 * Decides the TLS segment from .tdata and .tbss and checks it against the kernel's limits (one PT_TLS, at most 1 MiB, alignment at most 4096).
 */
int
lk_tls_layout(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Local-exec: address - thread pointer.
 */
int64_t
lk_tls_tp_offset(
	const struct lk_ctx *ctx,
	uint64_t address)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(address);

	ZC_STUB();
	return 0;
}

/*
 * Address - start of the TLS segment (no target bias).
 */
uint64_t
lk_tls_dtp_offset(
	const struct lk_ctx *ctx,
	uint64_t address)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(address);

	ZC_STUB();
	return 0;
}

/*
 * Executable output and symbol defined in it.
 */
int
lk_tls_relaxable(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/* Arm64 and riscv64. */
ZC_STUB_STATIC static int
tls_variant_one(
	const struct zc_target *target)
{
	ZC_UNUSED_PARAMETER(target);

	ZC_STUB();
	return 0;
}

/* 16 on arm64, else 0. */
ZC_STUB_STATIC static uint64_t
tls_gap(
	const struct zc_target *target)
{
	ZC_UNUSED_PARAMETER(target);

	ZC_STUB();
	return 0;
}
