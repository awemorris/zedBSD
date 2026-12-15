/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The console of the Raspberry Pi 4 and the Raspberry Pi 5: /dev/console
 * over the screen the firmware left on, and over the debug UART when the
 * build makes the serial line the console.
 *
 * The screen and the text on it are the generic boot framebuffer's and
 * framebuffer text console's; this file gives them the board's screen and
 * the UART, and reads the UART's receive FIFO into the console from a
 * kernel thread that looks at it every few milliseconds, so the console
 * needs no interrupt routing.  Without the serial console in the build
 * (CONFIG_RPI4_SERIAL_CONSOLE or CONFIG_RPI5_SERIAL_CONSOLE, off by
 * default) the port is left alone.  With it, the PL011 driver's line
 * operations are registered as the console's serial line, so that the
 * terminal can read and change the line's speed, framing and modem lines.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/platform/rpi-common/rpi-console.h"

#include <drivers/generic/boot-fb.h>
#include <drivers/generic/fb-text.h>
#include <drivers/serial/pl011.h>
#include <drivers/serial/uart-line.h>
#include <drivers/kapi/boot.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/irq.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/platform.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/tty.h>
#include <drivers/kapi/sched-priority.h>
#include <uapi/errno.h>

/*
 * The PL011 each board makes the console's serial line: on the Pi 4 the
 * one the firmware routes to GPIO 14 and 15 (config.txt disables
 * Bluetooth there), on the Pi 5 the one of the three-pin debug connector,
 * which shares nothing with the Bluetooth controller.
 *
 * Value referenced: Raspberry Pi Linux rpi-6.12.y
 * arch/arm64/boot/dts/broadcom/bcm2712.dtsi (uart10 under the soc node's
 * ranges).
 */
#define RPI_UART_BASE_PI4	0xfe201000ULL
#define RPI_UART_BASE_PI5	0x107d001000ULL

/*
 * A PL011's data and flag registers, and the flag's receive-empty and
 * transmit-full bits.
 *
 * Values referenced: ARM PrimeCell UART (PL011) Technical Reference
 * Manual, r1p5 (UARTDR, UARTFR and its RXFE and TXFF bits).
 */
#define RPI_UART_TX		0x00U
#define RPI_UART_RX		0x00U
#define RPI_UART_STATUS		0x18U
#define RPI_UART_RX_EMPTY	0x10U
#define RPI_UART_TX_FULL	0x20U

/* The bytes of the UART's registers the console maps. */
#define RPI_UART_WINDOW		0x1000U

/*
 * How long a write waits for room in the transmitter before dropping the
 * byte, and how many times it tries for the line before it writes without
 * it (a holder that stopped on a fatal error never lets go).
 */
#define RPI_UART_SPIN_LIMIT	100000U
#define RPI_UART_LOCK_SPIN_LIMIT	1000000U

/* Whether the serial line is the console (the board's serial-console option). */
#ifdef ARM64_SERIAL_CONSOLE
#define RPI_CONSOLE_SERIAL	1
#else
#define RPI_CONSOLE_SERIAL	0
#endif

/* The names under which each board's platform hands the screen over. */
#define RPI_FRAMEBUFFER_NAME_PI4	"rpi4.framebuffer"
#define RPI_FRAMEBUFFER_NAME_PI5	"rpi5.framebuffer"

/*
 * The firmware's pixel order as the screen's format value names it: blue
 * in the low byte, or red.
 */
#define RPI_FRAMEBUFFER_BLUE_FIRST	0U
#define RPI_FRAMEBUFFER_RED_FIRST	1U

/*
 * The bits every pixel carries set: none, since the firmware's planes take
 * the top byte as it is.
 */
#define RPI_FRAMEBUFFER_OPAQUE	0x00000000U

/* How often the receive FIFO is read, and how much of it at a time. */
#define RPI_CONSOLE_POLL_MS	10U
#define RPI_CONSOLE_DRAIN	64U

/*
 * The clock each board's PL011 runs from, which its divisor divides.
 *
 * Values referenced: the 48 MHz the Pi 4's config.txt fixes for the UART
 * (the hardware layer's divisor of 26 and 3/64 for 115200 assumes it) and
 * Raspberry Pi Linux rpi-6.12.y arch/arm64/boot/dts/broadcom/bcm2712.dtsi
 * (clk_uart's clock-frequency 9216000).
 */
#define RPI_UART_CLOCK_PI4	48000000U
#define RPI_UART_CLOCK_PI5	9216000U

/*
 * The UART's registers, mapped once by drv_rpi_console_init() when the
 * serial line is the console; NULL otherwise and when the mapping failed.
 * Never changed afterwards.
 */
static volatile uint8_t *uart_registers;

/*
 * The PL011 as the driver sees it, filled by drv_rpi_console_init() when
 * the serial line is the console and not changed afterwards but by the
 * driver's own output lock.
 *
 * Its output lock is nonzero while one processor writes a character to
 * the UART or changes the line; zero is free.  It keeps the processors'
 * writes from interleaving and keeps a character from going out while the
 * divisor is rewritten.  A sender takes it with interrupts off and for a
 * bounded time only.  The driver's line operations take the same lock.
 */
static struct drv_pl011 rpi_uart;

/*
 * What the board gives the console: the serial line when it is the
 * console.  Filled once by drv_rpi_console_init() before the console
 * starts and not changed afterwards.
 */
static struct drv_fb_text_board rpi_console_board;

/*
 * The kernel thread that reads the serial port, or NULL before input was
 * started.  It is created once and runs for the life of the system; the
 * pointer only keeps a second start from creating another.
 */
static struct thread *input_worker;

static void map_screen(const char *framebuffer_name);
static void serial_write(int character);
static void serial_write_byte(int character);
static uint32_t uart_read(unsigned offset);
static void uart_write(unsigned offset, uint32_t value);
static void console_input_worker(void *argument);

/*
 * Publishes the console: the screen, the serial line, the text console
 * over both, and the screen's /dev/graphics backend.
 */
void
drv_rpi_console_init(
	enum drv_rpi_board board)
{
	const char *framebuffer_name;
	uint64_t uart_physical;
	uint32_t uart_clock;
	void *mapped;
	int error;

	/* Names the board's UART and screen. */
	if (board == DRV_RPI_BOARD_PI5) {
		uart_physical = RPI_UART_BASE_PI5;
		uart_clock = RPI_UART_CLOCK_PI5;
		framebuffer_name = RPI_FRAMEBUFFER_NAME_PI5;
	} else {
		uart_physical = RPI_UART_BASE_PI4;
		uart_clock = RPI_UART_CLOCK_PI4;
		framebuffer_name = RPI_FRAMEBUFFER_NAME_PI4;
	}

	/* Maps the UART the console writes and reads, when the serial line is the console. */
	if (RPI_CONSOLE_SERIAL) {
		error = kern_device_map(uart_physical, RPI_UART_WINDOW, KERN_DEVICE_UNCACHED, &mapped);
		if (error == 0) {
			uart_registers = mapped;

			/* Describes the port to the PL011 driver, which has no interrupt here: the worker polls. */
			rpi_uart.physical = uart_physical;
			rpi_uart.base = (uintptr_t)mapped;
			rpi_uart.irq = 0;
			rpi_uart.receive = NULL;
			rpi_uart.input_started = false;
			rpi_uart.output_lock = 0U;
			drv_pl011_line_init(&rpi_uart, uart_clock, DRV_UART_BAUD_DEFAULT);
			rpi_console_board.serial_write = serial_write;
		}
	}

	/* Maps the screen; without one the console is the serial line alone. */
	map_screen(framebuffer_name);

	/* Starts the text console over the screen and the serial line. */
	drv_fb_text_init(&rpi_console_board);

	/* Offers the screen to /dev/graphics; without one there is no device. */
	error = drv_boot_fb_register_backend();
	if (error != 0 && error != ENODEV)
		kern_logf("graphics: firmware framebuffer not offered (%d)\n", error);
}

/*
 * Starts reading the serial port into the console.
 */
int
drv_rpi_console_start_input(
	void)
{
	int error;

	/* No reader without the serial console's port, nor a second one. */
	if (uart_registers == NULL || input_worker != NULL)
		return 0;

	/* Creates the reader; without it the console stays output only. */
	error = kthread_create(console_input_worker, NULL, SCHED_PRIORITY_DEFAULT, &input_worker);
	if (error != 0)
		return error;

	/* Lets the reader run. */
	thread_start(input_worker);

	/* Shows the console's terminals the serial line, so that they can read and change its settings. */
	tty_console_set_line(&drv_pl011_line_ops, &rpi_uart);

	/* Succeeded. */
	return 0;
}

/*
 * Hands the screen the platform names to the boot framebuffer driver, its
 * pixel order turned into the kernel's format.
 */
static void
map_screen(
	const char *framebuffer_name)
{
	struct kern_boot_framebuffer screen;
	int error;

	/* Reads the screen; a boot whose firmware allocated none has nothing to map. */
	error = kern_boot_framebuffer(framebuffer_name, &screen);
	if (error != 0 || screen.size == 0U)
		return;

	/* Names the pixel order in the kernel's terms; another value is left unmapped. */
	if (screen.format == RPI_FRAMEBUFFER_BLUE_FIRST) {
		screen.format = KERN_BOOT_FRAMEBUFFER_BGRX8888;
	} else if (screen.format == RPI_FRAMEBUFFER_RED_FIRST) {
		screen.format = KERN_BOOT_FRAMEBUFFER_RGBX8888;
	} else {
		return;
	}

	/* Maps it; a screen that cannot be mapped leaves the console on the serial line. */
	error = drv_boot_fb_init(&screen, RPI_FRAMEBUFFER_OPAQUE);
	if (error != 0)
		kern_logf("console: firmware framebuffer not mapped (%d)\n", error);
}

/*
 * Writes one byte to the UART, a carriage return before a newline; a byte
 * the transmitter never takes is dropped.
 *
 * Interrupts stay off and the other processors are kept out for a bounded
 * time, and the function never sleeps, so it may be used from an interrupt
 * and on a fatal stop.
 */
static void
serial_write(
	int character)
{
	bool interrupts_enabled;
	unsigned previous;
	unsigned spins;
	bool owned;

	/* Nothing to write without the serial console's port. */
	if (uart_registers == NULL)
		return;

	/* Keeps an interrupt's byte from coming between this one's wait and its write. */
	interrupts_enabled = kern_irq_disable();

	/*
	 * Takes the line from the other processors.  A holder that never lets
	 * go (one stopped on a fatal error, or this processor interrupted by
	 * a fatal stop inside the write) is waited for a bounded time only,
	 * and the byte then goes out without the line.
	 */
	owned = false;
	for (spins = 0; spins < RPI_UART_LOCK_SPIN_LIMIT; spins++) {
		/* Stops once this processor holds the line. */
		previous = __atomic_exchange_n(&rpi_uart.output_lock, 1U, __ATOMIC_ACQUIRE);
		if (previous == 0U) {
			owned = true;
			break;
		}
	}

	/* A terminal needs the carriage return to start the next line at its left. */
	if (character == '\n')
		serial_write_byte('\r');

	/* The character itself. */
	serial_write_byte(character);

	/* Lets the other processors write. */
	if (owned)
		__atomic_store_n(&rpi_uart.output_lock, 0U, __ATOMIC_RELEASE);

	/* Restores interrupts only when they were on. */
	if (interrupts_enabled)
		kern_irq_enable();
}

/*
 * Writes one byte to the UART once the transmitter has room, or drops it.
 * The caller holds the output line, or has given up waiting for it.
 */
static void
serial_write_byte(
	int character)
{
	unsigned spins;
	uint32_t status;

	/* Waits for room in the transmit FIFO. */
	for (spins = 0; spins < RPI_UART_SPIN_LIMIT; spins++) {
		status = uart_read(RPI_UART_STATUS);
		if ((status & RPI_UART_TX_FULL) == 0)
			break;
	}

	/* Drops the byte on a port that never drains. */
	if (spins == RPI_UART_SPIN_LIMIT)
		return;

	/* Queues the byte. */
	uart_write(RPI_UART_TX, (uint32_t)character & 0xffU);
}

/* Reads one register of the debug UART. */
static uint32_t
uart_read(
	unsigned offset)
{
	uint32_t value;

	/* Reads the register through the console's mapping of the device. */
	value = kern_mmio_read32(uart_registers + offset);

	/* Succeeded: the register value. */
	return value;
}

/* Writes one register of the debug UART. */
static void
uart_write(
	unsigned offset,
	uint32_t value)
{
	/* Writes the register through the console's mapping of the device. */
	kern_mmio_write32(uart_registers + offset, value);
}

/*
 * Moves what the serial port received into the console, with the error
 * the line reported for each byte.
 *
 * Nothing is translated: whether a carriage return becomes a newline and
 * which byte erases are the terminal's settings.  The registers are read
 * with the driver's output lock held, because the line operations disable
 * the UART while they change it; the bytes are kept aside and fed to the
 * console after the lock is let go, because the console may echo and an
 * echo takes the lock again.
 */
static void
console_input_worker(
	void *argument)
{
	uint8_t bytes[RPI_CONSOLE_DRAIN];
	enum tty_line_error errors[RPI_CONSOLE_DRAIN];
	bool interrupts_enabled;
	unsigned previous;
	unsigned spins;
	unsigned drained;
	unsigned count;
	uint32_t status;
	uint32_t data;
	uint64_t wake;
	uint64_t now;
	uint64_t poll_ticks;
	bool owned;

	/* The worker is given no argument. */
	(void)argument;

	/* Reads the port for the life of the system. */
	for (;;) {
		/* Keeps the processors' writes and line changes out while the registers are read. */
		interrupts_enabled = kern_irq_disable();
		owned = false;
		for (spins = 0; spins < RPI_UART_LOCK_SPIN_LIMIT; spins++) {
			/* Stops once this processor holds the line. */
			previous = __atomic_exchange_n(&rpi_uart.output_lock, 1U, __ATOMIC_ACQUIRE);
			if (previous == 0U) {
				owned = true;
				break;
			}
		}

		/* Takes at most one batch of received bytes. */
		count = 0;
		for (drained = 0; drained < RPI_CONSOLE_DRAIN; drained++) {
			/* Stops when the receive FIFO is empty. */
			status = uart_read(RPI_UART_STATUS);
			if ((status & RPI_UART_RX_EMPTY) != 0)
				break;

			/* Takes the byte and what the line said of it. */
			data = uart_read(RPI_UART_RX);
			bytes[count] = (uint8_t)data;
			errors[count] = drv_pl011_receive_error(data);
			count++;
		}

		/* Lets the other processors at the line. */
		if (owned)
			__atomic_store_n(&rpi_uart.output_lock, 0U, __ATOMIC_RELEASE);

		/* Restores interrupts only when they were on. */
		if (interrupts_enabled)
			kern_irq_enable();

		/* Hands the bytes to the console's line discipline. */
		for (drained = 0; drained < count; drained++)
			tty_console_input_byte_status(bytes[drained], errors[drained]);

		/* Waits until the next look at the port. */
		now = clock_ticks();
		poll_ticks = kern_ms_to_ticks(RPI_CONSOLE_POLL_MS);
		wake = now + poll_ticks;
		kern_thread_sleep_until(wake);
	}
}
