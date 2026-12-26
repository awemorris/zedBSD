/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stage A: Verilator RTL test of ns16550.c against real mp_uart16550.v.
 *   1. Divisor 54 TX->RX loopback of all 256 byte values (0x00..0xFF).
 *   2. RX FIFO overrun (>16 bytes received unread) reports LSR.OE.
 *   3. IRQ line asserts on received byte and drops once the handler reads RBR.
 */

#include "bridge.h"

#include "Vmp_uart16550.h"
#include "verilated.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" {
#include <drivers/generic/fdt.h>
#include <drivers/serial/ns16550.h>
}

namespace {

constexpr uint64_t UART_BASE = 0x10000000ULL;
constexpr size_t   UART_SIZE = 0x1000U;
constexpr uint32_t UART_CLK_HZ = 100000000U;
constexpr uint32_t UART_IRQ = 1U;

Vmp_uart16550 *g_dut = nullptr;
bool g_auto_irq = true;

void
tick_one()
{
	/* Loopback TX pad directly to RX pad */
	g_dut->uart_rx_i = g_dut->uart_tx_o;
	g_dut->clk = 1;
	g_dut->eval();
	g_dut->clk = 0;
	g_dut->eval();
}

void
uart_step(uint64_t cycles)
{
	for (uint64_t i = 0; i < cycles; i++) {
		tick_one();
		if (g_auto_irq && g_dut->irq_o)
			rtl_irq_poll();
	}
}

uint32_t
uart_read32(uint32_t offset)
{
	g_dut->s_axi_araddr = offset & 0xfffU;
	g_dut->s_axi_arprot = 0;
	g_dut->s_axi_arvalid = 1;
	g_dut->s_axi_rready = 1;

	int guard = 0;
	while (!g_dut->s_axi_arready) {
		tick_one();
		if (++guard > 1000) {
			std::fprintf(stderr, "FAIL [uart]: AXI ARREADY timeout\n");
			std::exit(1);
		}
	}
	tick_one();
	g_dut->s_axi_arvalid = 0;

	guard = 0;
	while (!g_dut->s_axi_rvalid) {
		tick_one();
		if (++guard > 1000) {
			std::fprintf(stderr, "FAIL [uart]: AXI RVALID timeout\n");
			std::exit(1);
		}
	}
	uint32_t data = g_dut->s_axi_rdata;
	tick_one();
	g_dut->s_axi_rready = 0;
	return data;
}

void
uart_write32(uint32_t offset, uint32_t value, uint8_t strb)
{
	g_dut->s_axi_awaddr = offset & 0xfffU;
	g_dut->s_axi_awprot = 0;
	g_dut->s_axi_awvalid = 1;
	g_dut->s_axi_wdata = value;
	g_dut->s_axi_wstrb = strb & 0x0fU;
	g_dut->s_axi_wvalid = 1;
	g_dut->s_axi_bready = 1;

	bool aw_done = false, w_done = false;
	int guard = 0;
	while (!aw_done || !w_done) {
		if (!aw_done && g_dut->s_axi_awready)
			aw_done = true;
		if (!w_done && g_dut->s_axi_wready)
			w_done = true;
		tick_one();
		if (aw_done)
			g_dut->s_axi_awvalid = 0;
		if (w_done)
			g_dut->s_axi_wvalid = 0;
		if (++guard > 1000) {
			std::fprintf(stderr, "FAIL [uart]: AXI AW/W timeout\n");
			std::exit(1);
		}
	}

	guard = 0;
	while (!g_dut->s_axi_bvalid) {
		tick_one();
		if (++guard > 1000) {
			std::fprintf(stderr, "FAIL [uart]: AXI BVALID timeout\n");
			std::exit(1);
		}
	}
	tick_one();
	g_dut->s_axi_bready = 0;
}

bool
uart_irq_level()
{
	return g_dut->irq_o != 0;
}

struct rx_event {
	uint8_t byte;
	enum tty_line_error err;
};

std::vector<rx_event> g_rx;

void
rx_callback(uint8_t byte, enum tty_line_error error)
{
	g_rx.push_back({byte, error});
}

} // namespace

int
main(int argc, char **argv)
{
	Verilated::commandArgs(argc, argv);
	g_dut = new Vmp_uart16550;

	/* Reset RTL */
	g_dut->clk = 0;
	g_dut->rst_n = 0;
	g_dut->bus_rst_n = 0;
	g_dut->uart_rx_i = 1;
	g_dut->rx_inj_valid_i = 0;
	g_dut->rx_inj_data_i = 0;
	g_dut->s_axi_awvalid = 0;
	g_dut->s_axi_wvalid = 0;
	g_dut->s_axi_bready = 0;
	g_dut->s_axi_arvalid = 0;
	g_dut->s_axi_rready = 0;
	for (int i = 0; i < 10; i++)
		tick_one();
	g_dut->rst_n = 1;
	g_dut->bus_rst_n = 1;
	for (int i = 0; i < 4; i++)
		tick_one();

	struct rtl_bridge_ops ops = {
		uart_read32,
		uart_write32,
		uart_step,
		uart_irq_level,
	};
	rtl_bridge_init(UART_BASE, UART_SIZE, &ops);

	/* Build FDT and probe ns16550.c */
	uint8_t fdt_blob[1024];
	size_t fdt_len = rtl_fdt_build_uart(fdt_blob, sizeof(fdt_blob),
					    UART_BASE, UART_SIZE,
					    2U, 4U, UART_CLK_HZ, UART_IRQ);
	struct drv_fdt fdt;
	int err = drv_fdt_open(&fdt, fdt_blob, fdt_len);
	if (err != 0) {
		std::fprintf(stderr, "FAIL [uart]: drv_fdt_open=%d\n", err);
		return 1;
	}

	struct drv_ns16550 port;
	std::memset(&port, 0, sizeof(port));
	err = drv_ns16550_probe(&fdt, &port);
	if (err != 0) {
		std::fprintf(stderr, "FAIL [uart]: drv_ns16550_probe=%d\n", err);
		return 1;
	}

	/* Firmware-equivalent setup: divisor 54 (115200 baud @ 100 MHz), 8N1, FIFOs enabled */
	uart_write32(0x0c, 0x83, 0x01); /* LCR: DLAB=1, 8N1 */
	uart_write32(0x00, 54,   0x01); /* DLL = 54 */
	uart_write32(0x04, 0,    0x01); /* DLM = 0 */
	uart_write32(0x0c, 0x03, 0x01); /* LCR: DLAB=0, 8N1 */
	uart_write32(0x08, 0x07, 0x01); /* FCR: FIFO enable + clear */

	err = drv_ns16550_start_input(&port, rx_callback);
	if (err != 0) {
		std::fprintf(stderr, "FAIL [uart]: drv_ns16550_start_input=%d\n", err);
		return 1;
	}

	/* 1. Loopback 256 bytes (0x00..0xFF) at divisor 54 */
	g_rx.clear();
	g_auto_irq = true;
	for (unsigned b = 0; b < 256U; b++) {
		drv_ns16550_putc_polled(&port, static_cast<uint8_t>(b));
		/* Advance enough clocks for TX->RX frame (10 bits * 16 * 54 = 8640 cycles) */
		rtl_advance_cycles(10000);
	}
	rtl_advance_cycles(20000);

	if (g_rx.size() != 256U) {
		std::fprintf(stderr, "FAIL [uart]: loopback got %zu bytes, expected 256\n", g_rx.size());
		return 1;
	}
	for (unsigned b = 0; b < 256U; b++) {
		if (g_rx[b].byte != static_cast<uint8_t>(b) || g_rx[b].err != TTY_LINE_ERROR_NONE) {
			std::fprintf(stderr, "FAIL [uart]: loopback mismatch at %u: got 0x%02x err=%d\n",
				     b, g_rx[b].byte, static_cast<int>(g_rx[b].err));
			return 1;
		}
	}
	std::printf("PASS [uart]: 256-byte loopback @ divisor 54\n");

	/* 2. RX FIFO overrun (>16 bytes unread) -> LSR.OE */
	g_rx.clear();
	g_auto_irq = false;
	for (unsigned b = 0; b < 20U; b++) {
		drv_ns16550_putc_polled(&port, static_cast<uint8_t>(0x40U + b));
		rtl_advance_cycles(10000);
	}
	rtl_advance_cycles(20000);

	/* Now let the driver's IRQ handler drain and report the overrun */
	g_auto_irq = true;
	rtl_irq_poll();
	rtl_advance_cycles(100);

	bool saw_overrun = false;
	for (const auto &ev : g_rx) {
		if (ev.err == TTY_LINE_ERROR_OVERRUN)
			saw_overrun = true;
	}
	if (!saw_overrun) {
		std::fprintf(stderr, "FAIL [uart]: expected TTY_LINE_ERROR_OVERRUN after >16 unread bytes (got %zu events)\n",
			     g_rx.size());
		return 1;
	}
	std::printf("PASS [uart]: RX overrun (>16 bytes) -> LSR.OE detected\n");

	/* 3. IRQ line asserts on received byte and drops on RBR read */
	g_rx.clear();
	g_auto_irq = false;
	if (rtl_irq_is_asserted()) {
		std::fprintf(stderr, "FAIL [uart]: IRQ still asserted before single-byte test\n");
		return 1;
	}
	drv_ns16550_putc_polled(&port, 0x5AU);
	rtl_advance_cycles(12000);
	if (!rtl_irq_is_asserted()) {
		std::fprintf(stderr, "FAIL [uart]: IRQ did not assert after receiving 0x5A\n");
		return 1;
	}
	rtl_irq_poll();
	rtl_advance_cycles(4);
	if (rtl_irq_is_asserted()) {
		std::fprintf(stderr, "FAIL [uart]: IRQ did not drop after handler read RBR\n");
		return 1;
	}
	if (g_rx.size() != 1U || g_rx[0].byte != 0x5AU) {
		std::fprintf(stderr, "FAIL [uart]: single-byte IRQ got %zu bytes\n", g_rx.size());
		return 1;
	}
	std::printf("PASS [uart]: IRQ line drops after read\n");

	g_dut->final();
	delete g_dut;
	return 0;
}
