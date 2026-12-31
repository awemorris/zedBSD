/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The riscv64 early text console.
 */

#ifndef KERN_HAL_RISCV64_CONS_H
#define KERN_HAL_RISCV64_CONS_H

struct drv_early_text;

void
riscv64_cons_putc(
	int character);

void
riscv64_cons_redraw(
	void);

void
riscv64_cons_detach_screen(
	void);

void
riscv64_cons_reveal_fatal(
	void);

const struct drv_early_text *
riscv64_cons_early_text(
	void);

#endif
