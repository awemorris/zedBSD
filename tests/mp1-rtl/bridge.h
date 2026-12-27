/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C/C++ bridge between zedBSD drivers (kern_mmio_*, clock, IRQ, sleep)
 * and Verilator-compiled peripheral RTL running at 100 MHz.
 */

#ifndef TESTS_MP1_RTL_BRIDGE_H
#define TESTS_MP1_RTL_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t (*rtl_read32_fn)(uint32_t offset);
typedef void (*rtl_write32_fn)(uint32_t offset, uint32_t value, uint8_t strb);
typedef void (*rtl_step_fn)(uint64_t cycles);
typedef bool (*rtl_irq_level_fn)(void);
typedef void (*rtl_mmio_hook_fn)(uint32_t offset, bool is_write, uint32_t value);

struct rtl_bridge_ops {
	rtl_read32_fn read32;
	rtl_write32_fn write32;
	rtl_step_fn step;
	rtl_irq_level_fn irq_level;
};

/* Registers the active Verilator peripheral backend and its MMIO window. */
void rtl_bridge_init(uint64_t phys_base, size_t size,
		     const struct rtl_bridge_ops *ops);

/* Optional hook called around MMIO accesses (e.g. to inject a 1 ms FIFO pause). */
void rtl_bridge_set_mmio_hook(rtl_mmio_hook_fn hook);

/* Low-level MMIO & clock helpers called by kernel-fakes.c. */
uint32_t rtl_mmio_read32(uintptr_t addr);
void rtl_mmio_write32(uintptr_t addr, uint32_t value);
uint8_t rtl_mmio_read8(uintptr_t addr);
void rtl_mmio_write8(uintptr_t addr, uint8_t value);

uint64_t rtl_clock_cycles(void);
uint64_t rtl_clock_ns(void);
void rtl_advance_cycles(uint64_t cycles);
void rtl_advance_us(uint64_t us);

/* Interrupt delivery helpers. */
void rtl_irq_set_handler(int irq, void (*fn)(int, uintptr_t, void *), void *arg);
void rtl_irq_set_enabled(bool enabled);
bool rtl_irq_is_asserted(void);
void rtl_irq_poll(void);

/* Accessors for fake kernel state checked by test scenarios. */
int rtl_fake_preempt_depth(void);
int rtl_fake_locks_held(void);
void rtl_fake_reset_stats(void);

/* Minimal FDT builders for UART and SDIO nodes. */
size_t rtl_fdt_build_uart(uint8_t *buf, size_t cap,
			  uint64_t base, uint64_t size,
			  uint32_t reg_shift, uint32_t io_width,
			  uint32_t clock_hz, uint32_t irq);
size_t rtl_fdt_build_sdio(uint8_t *buf, size_t cap,
			  uint64_t base, uint64_t size,
			  uint32_t clock_hz, uint32_t max_freq,
			  uint32_t bus_width);

#ifdef __cplusplus
}
#endif

#endif
