/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "bridge.h"

#include <cstdio>
#include <cstdlib>

namespace {

uint64_t g_phys_base = 0;
size_t g_window_size = 0;
struct rtl_bridge_ops g_ops = {};
rtl_mmio_hook_fn g_mmio_hook = nullptr;
uint64_t g_cycles = 0;

int g_irq_num = -1;
void (*g_irq_fn)(int, uintptr_t, void *) = nullptr;
void *g_irq_arg = nullptr;
bool g_irq_enabled = false;
bool g_in_irq = false;

uint32_t
addr_to_offset(uintptr_t addr)
{
	if (addr < static_cast<uintptr_t>(g_phys_base) ||
	    addr - static_cast<uintptr_t>(g_phys_base) >= g_window_size) {
		std::fprintf(stderr, "FAIL: MMIO address 0x%llx outside window [0x%llx, +0x%zx)\n",
			     static_cast<unsigned long long>(addr),
			     static_cast<unsigned long long>(g_phys_base),
			     g_window_size);
		std::exit(1);
	}
	return static_cast<uint32_t>(addr - static_cast<uintptr_t>(g_phys_base));
}

} // namespace

extern "C" {

void
rtl_bridge_init(uint64_t phys_base, size_t size,
		const struct rtl_bridge_ops *ops)
{
	g_phys_base = phys_base;
	g_window_size = size;
	g_ops = *ops;
	g_mmio_hook = nullptr;
	g_cycles = 0;
	g_irq_num = -1;
	g_irq_fn = nullptr;
	g_irq_arg = nullptr;
	g_irq_enabled = false;
	g_in_irq = false;
}

void
rtl_bridge_set_mmio_hook(rtl_mmio_hook_fn hook)
{
	g_mmio_hook = hook;
}

uint32_t
rtl_mmio_read32(uintptr_t addr)
{
	uint32_t off = addr_to_offset(addr);
	uint32_t val = g_ops.read32(off);
	if (g_mmio_hook != nullptr)
		g_mmio_hook(off, false, val);
	return val;
}

void
rtl_mmio_write32(uintptr_t addr, uint32_t value)
{
	uint32_t off = addr_to_offset(addr);
	g_ops.write32(off, value, 0x0fU);
	if (g_mmio_hook != nullptr)
		g_mmio_hook(off, true, value);
}

uint8_t
rtl_mmio_read8(uintptr_t addr)
{
	uint32_t off = addr_to_offset(addr);
	uint32_t aligned = off & ~3U;
	unsigned shift = (off & 3U) * 8U;
	uint32_t val = g_ops.read32(aligned);
	return static_cast<uint8_t>((val >> shift) & 0xffU);
}

void
rtl_mmio_write8(uintptr_t addr, uint8_t value)
{
	uint32_t off = addr_to_offset(addr);
	uint32_t aligned = off & ~3U;
	unsigned lane = off & 3U;
	uint32_t word = static_cast<uint32_t>(value) << (lane * 8U);
	g_ops.write32(aligned, word, static_cast<uint8_t>(1U << lane));
}

uint64_t
rtl_clock_cycles(void)
{
	return g_cycles;
}

uint64_t
rtl_clock_ns(void)
{
	/* 100 MHz peripheral clock -> 10 ns per cycle */
	return g_cycles * 10ULL;
}

void
rtl_advance_cycles(uint64_t cycles)
{
	if (cycles == 0)
		return;
	g_cycles += cycles;
	g_ops.step(cycles);
}

void
rtl_advance_us(uint64_t us)
{
	/* 100 cycles per microsecond at 100 MHz */
	rtl_advance_cycles(us * 100ULL);
}

void
rtl_irq_set_handler(int irq, void (*fn)(int, uintptr_t, void *), void *arg)
{
	g_irq_num = irq;
	g_irq_fn = fn;
	g_irq_arg = arg;
}

void
rtl_irq_set_enabled(bool enabled)
{
	g_irq_enabled = enabled;
}

bool
rtl_irq_is_asserted(void)
{
	return (g_ops.irq_level != nullptr) ? g_ops.irq_level() : false;
}

void
rtl_irq_poll(void)
{
	if (!g_irq_enabled || g_in_irq || g_irq_fn == nullptr)
		return;
	if (rtl_irq_is_asserted()) {
		g_in_irq = true;
		g_irq_fn(g_irq_num, static_cast<uintptr_t>(1), g_irq_arg);
		g_in_irq = false;
	}
}

} // extern "C"
