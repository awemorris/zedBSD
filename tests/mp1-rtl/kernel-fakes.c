/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Minimal kernel stubs for running zedBSD drivers against Verilator RTL.
 */

#include "bridge.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/cpu.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/irq.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/panic.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/tty.h>
#include <drivers/mmc/mmc-slot.h>
#include <kern/disk.h>
#include <kern/lock.h>

void kern_thread_sleep_until(uint64_t deadline_ticks);

static int g_preempt_depth;
static int g_locks_held;
static bool g_irq_global = true;
static uint64_t g_map_base;
static size_t g_map_size;

int
rtl_fake_preempt_depth(void)
{
	return g_preempt_depth;
}

int
rtl_fake_locks_held(void)
{
	return g_locks_held;
}

void
rtl_fake_reset_stats(void)
{
	g_preempt_depth = 0;
	g_locks_held = 0;
}

/* ------------------------------------------------------------------ MMIO */

uint8_t
kern_mmio_read8(const volatile void *address)
{
	return rtl_mmio_read8((uintptr_t)address);
}

uint16_t
kern_mmio_read16(const volatile void *address)
{
	(void)address;
	fprintf(stderr, "FAIL: unexpected 16-bit MMIO read\n");
	exit(1);
}

uint32_t
kern_mmio_read32(const volatile void *address)
{
	return rtl_mmio_read32((uintptr_t)address);
}

uint64_t
kern_mmio_read64(const volatile void *address)
{
	(void)address;
	fprintf(stderr, "FAIL: unexpected 64-bit MMIO read\n");
	exit(1);
}

void
kern_mmio_write8(volatile void *address, uint8_t value)
{
	rtl_mmio_write8((uintptr_t)address, value);
}

void
kern_mmio_write16(volatile void *address, uint16_t value)
{
	(void)address;
	(void)value;
	fprintf(stderr, "FAIL: unexpected 16-bit MMIO write\n");
	exit(1);
}

void
kern_mmio_write32(volatile void *address, uint32_t value)
{
	rtl_mmio_write32((uintptr_t)address, value);
}

void
kern_mmio_write64(volatile void *address, uint64_t value)
{
	(void)address;
	(void)value;
	fprintf(stderr, "FAIL: unexpected 64-bit MMIO write\n");
	exit(1);
}

/* ------------------------------------------------------------------ clock */

bool
kern_rtc_read_counter(uint64_t *counter, uint64_t *frequency_hz)
{
	*counter = rtl_clock_ns();
	*frequency_hz = 1000000000ULL;
	return true;
}

void
kern_usleep_range(unsigned min_us, unsigned max_us)
{
	(void)min_us;
	if (g_preempt_depth != 0) {
		fprintf(stderr, "FAIL: kern_usleep_range called with preemption off\n");
		exit(1);
	}
	rtl_advance_us((uint64_t)max_us);
}

uint64_t
kern_ms_to_ticks(uint64_t milliseconds)
{
	return milliseconds;
}

uint64_t
clock_ticks(void)
{
	return rtl_clock_ns() / 1000000ULL;
}

void
kern_thread_sleep_until(uint64_t deadline_ticks)
{
	uint64_t now = clock_ticks();
	if (deadline_ticks > now)
		rtl_advance_us((deadline_ticks - now) * 1000ULL);
}

/* ---------------------------------------------------------- preempt/lock */

void
kern_preempt_disable(void)
{
	g_preempt_depth++;
}

void
kern_preempt_enable(void)
{
	g_preempt_depth--;
	if (g_preempt_depth < 0) {
		fprintf(stderr, "FAIL: preemption enabled more than disabled\n");
		exit(1);
	}
}

int
mutex_init(struct mutex *mutex, enum lock_rank rank, const char *name)
{
	(void)rank;
	(void)name;
	mutex->locked = 0;
	return 0;
}

void
mutex_lock(struct mutex *mutex)
{
	if (mutex->locked != 0) {
		fprintf(stderr, "FAIL: mutex double lock\n");
		exit(1);
	}
	mutex->locked = 1;
	g_locks_held++;
}

void
mutex_unlock(struct mutex *mutex)
{
	if (mutex->locked == 0) {
		fprintf(stderr, "FAIL: mutex unlock while unlocked\n");
		exit(1);
	}
	mutex->locked = 0;
	g_locks_held--;
}

/* ------------------------------------------------------------- device/irq */

int
kern_device_map(uint64_t address, size_t size, unsigned attributes, void **mapped)
{
	(void)attributes;
	g_map_base = address;
	g_map_size = size;
	*mapped = (void *)(uintptr_t)address;
	return 0;
}

int
kern_device_unmap(void *mapped, size_t size)
{
	(void)mapped;
	(void)size;
	(void)g_map_base;
	(void)g_map_size;
	return 0;
}

/* A line's name is only for listing, so there is nothing to record. */
void
kern_irq_name(int irq, kern_irq_handler_t handler, void *argument, const char *name)
{
	(void)irq;
	(void)handler;
	(void)argument;
	(void)name;
}

int
kern_irq_register(int irq, kern_irq_handler_t handler, void *argument)
{
	rtl_irq_set_handler(irq, handler, argument);
	return 0;
}

void
kern_irq_unmask(int irq)
{
	(void)irq;
	rtl_irq_set_enabled(true);
}

void
kern_irq_send_eoi(kern_irq_ack_t acknowledge)
{
	(void)acknowledge;
}

bool
kern_irq_disable(void)
{
	bool prev = g_irq_global;
	g_irq_global = false;
	return prev;
}

void
kern_irq_enable(void)
{
	g_irq_global = true;
}

int
kern_panic_started(void)
{
	return 0;
}

void
tty_console_set_line(const struct tty_line_ops *ops, void *context)
{
	(void)ops;
	(void)context;
}

/* ------------------------------------------------------------------- disk */

static int g_bio_error;
static size_t g_bio_bytes;

struct disk *
disk_alloc(void)
{
	return (struct disk *)calloc(1, sizeof(struct disk));
}

int
disk_create(struct disk *disk)
{
	(void)disk;
	return 0;
}

int
disk_destroy(struct disk *disk)
{
	free(disk);
	return 0;
}

void
disk_set_stats_kind(struct disk *disk, uint32_t kind)
{
	(void)disk;
	(void)kind;
}

void
disk_media_gone(struct disk *disk)
{
	(void)disk;
}

void
disk_persistence_forget(struct disk *disk)
{
	(void)disk;
}

void
bio_complete(struct bio *bio, int error, size_t transferred)
{
	(void)bio;
	g_bio_error = error;
	g_bio_bytes = transferred;
}

int
rtl_bio_last_error(void)
{
	return g_bio_error;
}

size_t
rtl_bio_last_bytes(void)
{
	return g_bio_bytes;
}

int
mmc_slot_register(const struct mmc_slot_config *config, struct disk *disk)
{
	(void)config;
	(void)disk;
	return 0;
}

/* --------------------------------------------------------------- kcrt/log */

void
kern_logf(const char *format, ...)
{
	va_list ap;
	va_start(ap, format);
	vprintf(format, ap);
	va_end(ap);
}

/* ----------------------------------------------------------- FDT builders */

static void
fdt_put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

struct fdt_wr {
	uint8_t *buf;
	size_t cap;
	size_t struct_off;
	uint8_t strings[512];
	size_t str_len;
};

static uint32_t
fdt_add_str(struct fdt_wr *w, const char *s)
{
	size_t len = strlen(s) + 1;
	uint32_t off = (uint32_t)w->str_len;
	memcpy(w->strings + w->str_len, s, len);
	w->str_len += len;
	return off;
}

static void
fdt_tok(struct fdt_wr *w, uint32_t tok)
{
	fdt_put32(w->buf + w->struct_off, tok);
	w->struct_off += 4;
}

static void
fdt_begin_node(struct fdt_wr *w, const char *name)
{
	size_t len = strlen(name) + 1;
	size_t pad = (len + 3U) & ~3U;
	fdt_tok(w, 1U);
	memset(w->buf + w->struct_off, 0, pad);
	memcpy(w->buf + w->struct_off, name, len);
	w->struct_off += pad;
}

static void
fdt_end_node(struct fdt_wr *w)
{
	fdt_tok(w, 2U);
}

static void
fdt_prop_raw(struct fdt_wr *w, const char *name, const void *data, size_t len)
{
	uint32_t soff = fdt_add_str(w, name);
	size_t pad = (len + 3U) & ~3U;
	fdt_tok(w, 3U);
	fdt_tok(w, (uint32_t)len);
	fdt_tok(w, soff);
	if (pad > 0) {
		memset(w->buf + w->struct_off, 0, pad);
		memcpy(w->buf + w->struct_off, data, len);
		w->struct_off += pad;
	}
}

static void
fdt_prop_u32(struct fdt_wr *w, const char *name, uint32_t val)
{
	uint8_t b[4];
	fdt_put32(b, val);
	fdt_prop_raw(w, name, b, 4);
}

static void
fdt_prop_str(struct fdt_wr *w, const char *name, const char *s)
{
	fdt_prop_raw(w, name, s, strlen(s) + 1);
}

static size_t
fdt_finish(struct fdt_wr *w)
{
	size_t struct_size;
	size_t str_off;
	size_t total;

	fdt_tok(w, 9U); /* FDT_END */
	struct_size = w->struct_off - 40U;
	str_off = w->struct_off;
	memcpy(w->buf + str_off, w->strings, w->str_len);
	total = str_off + w->str_len;

	fdt_put32(w->buf + 0, 0xd00dfeedU);
	fdt_put32(w->buf + 4, (uint32_t)total);
	fdt_put32(w->buf + 8, 40U);
	fdt_put32(w->buf + 12, (uint32_t)str_off);
	fdt_put32(w->buf + 16, 40U); /* mem_rsvmap unused */
	fdt_put32(w->buf + 20, 17U);
	fdt_put32(w->buf + 24, 16U);
	fdt_put32(w->buf + 28, 0U);
	fdt_put32(w->buf + 32, (uint32_t)w->str_len);
	fdt_put32(w->buf + 36, (uint32_t)struct_size);
	return total;
}

size_t
rtl_fdt_build_uart(uint8_t *buf, size_t cap,
		   uint64_t base, uint64_t size,
		   uint32_t reg_shift, uint32_t io_width,
		   uint32_t clock_hz, uint32_t irq)
{
	struct fdt_wr w;
	uint8_t reg[16];

	memset(&w, 0, sizeof(w));
	w.buf = buf;
	w.cap = cap;
	w.struct_off = 40U;

	fdt_put32(reg + 0, (uint32_t)(base >> 32));
	fdt_put32(reg + 4, (uint32_t)base);
	fdt_put32(reg + 8, (uint32_t)(size >> 32));
	fdt_put32(reg + 12, (uint32_t)size);

	fdt_begin_node(&w, "");
	fdt_prop_u32(&w, "#address-cells", 2U);
	fdt_prop_u32(&w, "#size-cells", 2U);
	fdt_begin_node(&w, "uart@10000000");
	fdt_prop_str(&w, "compatible", "ns16550a");
	fdt_prop_str(&w, "status", "okay");
	fdt_prop_raw(&w, "reg", reg, sizeof(reg));
	fdt_prop_u32(&w, "reg-shift", reg_shift);
	fdt_prop_u32(&w, "reg-io-width", io_width);
	fdt_prop_u32(&w, "clock-frequency", clock_hz);
	fdt_prop_u32(&w, "interrupts", irq);
	fdt_end_node(&w);
	fdt_end_node(&w);
	return fdt_finish(&w);
}

size_t
rtl_fdt_build_sdio(uint8_t *buf, size_t cap,
		   uint64_t base, uint64_t size,
		   uint32_t clock_hz, uint32_t max_freq,
		   uint32_t bus_width)
{
	struct fdt_wr w;
	uint8_t reg[16];

	memset(&w, 0, sizeof(w));
	w.buf = buf;
	w.cap = cap;
	w.struct_off = 40U;

	fdt_put32(reg + 0, (uint32_t)(base >> 32));
	fdt_put32(reg + 4, (uint32_t)base);
	fdt_put32(reg + 8, (uint32_t)(size >> 32));
	fdt_put32(reg + 12, (uint32_t)size);

	fdt_begin_node(&w, "");
	fdt_prop_u32(&w, "#address-cells", 2U);
	fdt_prop_u32(&w, "#size-cells", 2U);
	fdt_begin_node(&w, "clk");
	fdt_prop_u32(&w, "phandle", 1U);
	fdt_prop_u32(&w, "clock-frequency", clock_hz);
	fdt_end_node(&w);
	fdt_begin_node(&w, "sdio@10020000");
	fdt_prop_str(&w, "compatible", "lumiere,mp1-sdio");
	fdt_prop_str(&w, "status", "okay");
	fdt_prop_raw(&w, "reg", reg, sizeof(reg));
	fdt_prop_u32(&w, "clocks", 1U);
	fdt_prop_u32(&w, "max-frequency", max_freq);
	fdt_prop_u32(&w, "bus-width", bus_width);
	fdt_end_node(&w);
	fdt_end_node(&w);
	return fdt_finish(&w);
}
