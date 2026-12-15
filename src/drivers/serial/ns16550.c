/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A memory-mapped 16550-compatible UART.
 *
 * The device tree says where the registers are, how far apart they lie
 * (reg-shift) and how wide an access must be (reg-io-width), and which
 * interrupt the UART raises.  The line's speed and framing are the
 * firmware's: neither the divisor nor the line control register is written,
 * so the console the firmware set up keeps working.
 *
 * Reading is by interrupt.  The handler drains what the receiver holds, a
 * bounded number of bytes per interrupt, and hands each byte to the
 * receiver function its starter gave.
 *
 * Sending is by polling, for a kernel that writes its console's characters
 * to the line itself: each byte waits a bounded time for the transmitter,
 * with interrupts off and the other processors kept out, and is dropped if
 * the transmitter never frees.  It never sleeps, so the kernel's character
 * path may use it from an interrupt and on a fatal stop.
 *
 * The UART the firmware's console uses is the one the device tree's
 * /chosen/stdout-path names, either by its path or by an alias the
 * /aliases node resolves to a path.
 *
 * The Synopsys DesignWare UART is a 16550 with one more interrupt: a write
 * to the line control register while the UART is busy is ignored and raises
 * a "busy detect" interrupt, which stays raised until the UART status
 * register is read.  Nothing here writes that register, but the firmware
 * may have, so the handler clears the condition when it finds it.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/serial/ns16550.h>

#include <drivers/generic/fdt.h>
#include <drivers/serial/uart-line.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/irq.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/tty.h>
#include <uapi/errno.h>

/*
 * The registers, as register numbers before the device tree's reg-shift
 * spaces them out, and the bits of them the driver uses.
 *
 * Values referenced: the 16550 UART register map as the National
 * Semiconductor PC16550D data sheet defines it (receiver buffer and
 * transmitter holding 0, interrupt enable 1, interrupt identification 2,
 * line status 5; the received-data-available enable bit, the interrupt
 * identity field, the data-ready and transmitter-holding-register-empty
 * status bits).
 */
#define NS16550_RECEIVER_BUFFER		0U
#define NS16550_TRANSMITTER_HOLDING	0U
#define NS16550_INTERRUPT_ENABLE	1U
#define NS16550_INTERRUPT_IDENTITY	2U
#define NS16550_LINE_STATUS		5U
#define NS16550_ENABLE_RECEIVED_DATA	0x01U
#define NS16550_IDENTITY_MASK		0x0fU
#define NS16550_STATUS_DATA_READY	0x01U
#define NS16550_STATUS_TRANSMIT_EMPTY	0x20U

/*
 * The DesignWare UART's status register and the interrupt identity of its
 * busy-detect condition.
 *
 * Values referenced: Linux 6.8.12 drivers/tty/serial/8250/8250_dw.c (the
 * UART status register's register number and the busy-detect value of the
 * interrupt identification register).
 */
#define DW_UART_STATUS			0x1fU
#define DW_UART_IDENTITY_BUSY		0x07U

/*
 * The registers the line operations use besides those above, as register
 * numbers, and the bits of them: the divisor latch's two bytes (reached
 * through the line control register's latch-access bit), the FIFO control,
 * line control and modem control registers.
 *
 * Values referenced: Linux 7.2 include/uapi/linux/serial_reg.h (FCR 2,
 * LCR 3, MCR 4, DLL 0, DLM 1; FCR enable 0x01, clear receive 0x02, clear
 * transmit 0x04; LCR word length 1:0, stop 0x04, parity 0x08, even 0x10,
 * stick 0x20, break 0x40, divisor latch access 0x80; MCR DTR 0x01, RTS
 * 0x02, OUT2 0x08, loopback 0x10; LSR overrun 0x02, parity 0x04, framing
 * 0x08, break 0x10, transmitter empty 0x40).
 */
#define NS16550_DIVISOR_LOW		0U
#define NS16550_DIVISOR_HIGH		1U
#define NS16550_FIFO_CONTROL		2U
#define NS16550_LINE_CONTROL		3U
#define NS16550_MODEM_CONTROL		4U
#define NS16550_FIFO_ENABLE		0x01U
#define NS16550_FIFO_CLEAR		0x06U
#define NS16550_LINE_WORD_MASK		0x03U
#define NS16550_LINE_WORD_5		0x00U
#define NS16550_LINE_STOP_TWO		0x04U
#define NS16550_LINE_PARITY		0x08U
#define NS16550_LINE_PARITY_EVEN	0x10U
#define NS16550_LINE_PARITY_STICK	0x20U
#define NS16550_LINE_BREAK		0x40U
#define NS16550_LINE_LATCH_ACCESS	0x80U
#define NS16550_MODEM_DTR		0x01U
#define NS16550_MODEM_RTS		0x02U
#define NS16550_MODEM_LOOPBACK		0x10U
#define NS16550_STATUS_OVERRUN		0x02U
#define NS16550_STATUS_PARITY_ERROR	0x04U
#define NS16550_STATUS_FRAMING_ERROR	0x08U
#define NS16550_STATUS_BREAK		0x10U
#define NS16550_STATUS_TRANSMITTER_EMPTY 0x40U

/*
 * The DesignWare UART's busy bit in its status register, and the byte
 * offset of its fractional divisor register, which does not move with the
 * device tree's register spacing.
 *
 * Values referenced: Linux 7.2 drivers/tty/serial/8250/8250_dw.c (the
 * status register's busy bit 0) and 8250_dwlib.h (the divisor latch
 * fraction register at 0xc0).
 */
#define DW_UART_STATUS_BUSY		0x01U
#define DW_UART_FRACTION		0xc0U

/*
 * How long the line operations wait for the transmitter to empty with
 * interrupts off, and how many times a busy DesignWare UART is asked to
 * go idle before the change is given up.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/8250/8250_dw.c
 * (dw8250_idle_enter retries four times to clear the FIFOs until the
 * status register says the UART is not busy).
 */
#define NS16550_EMPTY_WAIT_MILLISECONDS	5U
#define NS16550_IDLE_ATTEMPTS		4U

/* The deepest FIFO a drain has to wait out: a DesignWare UART's may be this deep. */
#define NS16550_FIFO_DEPTH		64U

/* How long a drain sleeps between two looks at the transmitter, in ticks. */
#define NS16550_DRAIN_SLEEP_TICKS	1U

/* How much longer than asked a break may last: the sleep's slack, in microseconds. */
#define NS16550_BREAK_SLACK_MICROSECONDS 10000U

/*
 * How many bytes one interrupt takes.  A line that never stops delivering
 * must not keep the processor in the handler for ever; what is left raises
 * the interrupt again.
 */
#define NS16550_DRAIN_LIMIT		64U

/*
 * How much address space the registers are mapped with when the tree gives
 * no size: the sixteen-register window at the widest spacing.
 */
#define NS16550_DEFAULT_WINDOW		0x100U

/*
 * How many times a sender reads the line status for a free transmitter
 * before it drops the byte, and how many times it tries for the line
 * before it sends without it (a holder that stopped on a fatal error never
 * lets go).
 */
#define NS16550_TRANSMIT_WAIT_LIMIT	100000U
#define NS16550_LOCK_SPIN_LIMIT		1000000U

/*
 * The tokens of a flattened device tree's structure block that a path
 * walk meets before the root node, and the longest alias name looked up.
 *
 * Values referenced: Devicetree Specification v0.4, section 5.4.1
 * (FDT_BEGIN_NODE 0x1, FDT_NOP 0x4).
 */
#define NS16550_FDT_BEGIN_NODE		0x00000001U
#define NS16550_FDT_NOP			0x00000004U
#define NS16550_ALIAS_MAX		32U

/* Marks a parameter the interrupt handler's signature carries but the driver does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * The device-tree compatible strings of the UARTs the driver takes, in the
 * order they are looked for.  The second field says whether the UART is a
 * DesignWare one with the busy-detect interrupt.
 */
struct ns16550_compatible {
	const char *name;
	bool busy_detect;
};

/*
 * What a busy DesignWare UART's registers held before it was brought to
 * rest for a change, so that they can be put back.
 */
struct ns16550_idle {
	uint32_t interrupt_enable;
	uint32_t modem_control;
};

/*
 * What one look at the line's registers found: the settings as the
 * terminal sees them, the line control register itself, and whether the
 * speed could be worked out from the divisor.
 */
struct ns16550_line_state {
	struct tty_line_settings settings;
	uint32_t line_control;
	bool baud_known;
};

/*
 * The UARTs the driver recognizes, fixed at build time.
 */
static const struct ns16550_compatible ns16550_compatibles[] = {
	{"ns16550a", false},
	{"ns16550", false},
	{"snps,dw-apb-uart", true}
};

static void line_get(void *line, struct tty_line_settings *actual);
static unsigned line_set(void *line, const struct tty_line_settings *wanted, unsigned items, struct tty_line_settings *actual);
static void line_modem(void *line, int assert);
static void line_send_break(void *line, unsigned milliseconds);
static int line_drain(void *line);
static void line_send_control(void *line, uint8_t byte);

/*
 * The line operations of a console UART, for tty_console_set_line() with
 * the port as the line.  Constant for the life of the system.
 */
const struct tty_line_ops drv_ns16550_line_ops = {
	.get = line_get,
	.set = line_set,
	.modem = line_modem,
	.send_break = line_send_break,
	.drain = line_drain,
	.send_control = line_send_control
};

static int find_uart(const struct drv_fdt *fdt, uint32_t *node, bool *busy_detect);
static int map_uart(const struct drv_fdt *fdt, uint32_t node, bool busy_detect, bool need_interrupt, struct drv_ns16550 *port);
static int console_node(const struct drv_fdt *fdt, uint32_t *node);
static int node_kind(const struct drv_fdt *fdt, uint32_t node, bool *busy_detect);
static int find_path(const struct drv_fdt *fdt, const char *path, uint32_t length, uint32_t *node);
static int find_child(const struct drv_fdt *fdt, uint32_t parent, const char *component, uint32_t length, uint32_t *child);
static int root_node(const struct drv_fdt *fdt, uint32_t *node);
static int node_name(const struct drv_fdt *fdt, uint32_t node, const char **name, uint32_t *length);
static int string_property(const struct drv_fdt *fdt, uint32_t node, const char *name, const char **string, uint32_t *length);
static uint32_t blob_be32(const uint8_t *bytes);
static uint32_t read_cell_property(const struct drv_fdt *fdt, uint32_t node, const char *name, uint32_t fallback, int *error);
static uint32_t read_register(const struct drv_ns16550 *port, unsigned number);
static void write_register(const struct drv_ns16550 *port, unsigned number, uint32_t value);
static void drain_receiver(struct drv_ns16550 *port, bool deliver);
static void uart_interrupt(int irq, kern_irq_ack_t acknowledge, void *argument);
static bool lock_output(struct drv_ns16550 *port, bool *interrupts_enabled);
static void unlock_output(struct drv_ns16550 *port, bool owned, bool interrupts_enabled);
static bool wait_transmitter_empty(struct drv_ns16550 *port);
static bool idle_enter(struct drv_ns16550 *port, struct ns16550_idle *idle);
static void idle_exit(struct drv_ns16550 *port, const struct ns16550_idle *idle);
static bool begin_change(struct drv_ns16550 *port, struct ns16550_idle *idle);
static void end_change(struct drv_ns16550 *port, const struct ns16550_idle *idle);
static void read_line(struct drv_ns16550 *port, struct ns16550_line_state *state);
static void read_line_unlatched(struct drv_ns16550 *port, struct ns16550_line_state *state);
static uint32_t build_line_control(const struct ns16550_line_state *before, const struct tty_line_settings *wanted, unsigned items, unsigned *attempted);
static void write_line(struct drv_ns16550 *port, uint32_t line_control, bool change_baud, uint32_t divisor);
static void set_break(struct drv_ns16550 *port, bool on);
static enum tty_line_error receive_error(uint32_t status);
static uint32_t fallback_speed(const struct drv_ns16550 *port);

/*
 * Finds the first present UART the device tree describes and maps it.
 */
int
drv_ns16550_probe(
	const struct drv_fdt *fdt,
	struct drv_ns16550 *port)
{
	uint32_t node;
	bool busy_detect;
	int error;

	/* Refuses a missing tree or result. */
	if (fdt == NULL || port == NULL)
		return EINVAL;

	/* Finds the UART's node and whether it is a DesignWare one. */
	error = find_uart(fdt, &node, &busy_detect);
	if (error != 0)
		return error;

	/* Maps it; a UART read by interrupt needs one. */
	error = map_uart(fdt, node, busy_detect, true, port);
	if (error != 0)
		return error;

	/* Succeeded: the UART's registers are reachable. */
	return 0;
}

/*
 * Finds the UART the device tree's /chosen/stdout-path names and maps it.
 */
int
drv_ns16550_probe_console(
	const struct drv_fdt *fdt,
	struct drv_ns16550 *port)
{
	uint32_t node;
	bool busy_detect;
	bool present;
	int error;

	/* Refuses a missing tree or result. */
	if (fdt == NULL || port == NULL)
		return EINVAL;

	/* Finds the node the console names. */
	error = console_node(fdt, &node);
	if (error != 0)
		return error;

	/* A console the tree marks as not present is not used. */
	present = drv_fdt_node_enabled(fdt, node);
	if (!present)
		return ENOENT;

	/* Refuses a node that is not a UART the driver knows. */
	error = node_kind(fdt, node, &busy_detect);
	if (error != 0)
		return error;

	/* Maps it; a console only sent to needs no interrupt. */
	error = map_uart(fdt, node, busy_detect, false, port);
	if (error != 0)
		return error;

	/* Succeeded: the console's registers are reachable. */
	return 0;
}

/*
 * Starts taking received bytes by interrupt.
 */
int
drv_ns16550_start_input(
	struct drv_ns16550 *port,
	drv_ns16550_receive_t receive)
{
	uint32_t enable;
	int error;

	/* Refuses a missing port or receiver, and a second start. */
	if (port == NULL || receive == NULL)
		return EINVAL;
	if (port->input_started)
		return EBUSY;

	/* A UART without an interrupt cannot be read by interrupt. */
	if (port->irq == 0)
		return ENOENT;

	/* Installs the handler; the interrupt stays masked until the end. */
	error = kern_irq_register(port->irq, uart_interrupt, port);
	if (error != 0)
		return error;

	/*
	 * Drops what the line carried before anything could read it: a line
	 * connected since power-on may have carried anything, and the first
	 * byte the reader sees must be the first one typed to it.
	 */
	drain_receiver(port, false);

	/*
	 * Publishes the receiver before the interrupt can run: the handler
	 * delivers only once input_started is set.
	 */
	port->receive = receive;
	port->input_started = true;

	/* Has the UART raise its interrupt when a byte arrives. */
	enable = read_register(port, NS16550_INTERRUPT_ENABLE);
	enable |= NS16550_ENABLE_RECEIVED_DATA;
	write_register(port, NS16550_INTERRUPT_ENABLE, enable);

	/* Lets the interrupt through to the handler. */
	kern_irq_unmask(port->irq);

	/* Succeeded: received bytes go to the receiver. */
	return 0;
}

/*
 * Sends one byte once the transmitter is free, or drops it.
 */
void
drv_ns16550_putc_polled(
	struct drv_ns16550 *port,
	uint8_t byte)
{
	bool interrupts_enabled;
	unsigned previous;
	unsigned spins;
	unsigned waited;
	uint32_t status;
	bool owned;

	/* Ignores a missing port. */
	if (port == NULL)
		return;

	/* Keeps an interrupt's byte from coming between this one's wait and its write. */
	interrupts_enabled = kern_irq_disable();

	/*
	 * Takes the line from the other processors.  A holder that never lets
	 * go (one stopped on a fatal error, or this processor interrupted by
	 * a fatal stop inside the send) is waited for a bounded time only,
	 * and the byte then goes out without the line.
	 */
	owned = false;
	for (spins = 0; spins < NS16550_LOCK_SPIN_LIMIT; spins++) {
		/* Stops once this processor holds the line. */
		previous = __atomic_exchange_n(&port->output_lock, 1U, __ATOMIC_ACQUIRE);
		if (previous == 0U) {
			owned = true;
			break;
		}
	}

	/* Waits a bounded time for the transmitter's holding register. */
	for (waited = 0; waited < NS16550_TRANSMIT_WAIT_LIMIT; waited++) {
		/* Stops once the transmitter can take a byte. */
		status = read_register(port, NS16550_LINE_STATUS);
		if ((status & NS16550_STATUS_TRANSMIT_EMPTY) != 0)
			break;
	}

	/* Sends the byte, unless the transmitter never became free. */
	if (waited < NS16550_TRANSMIT_WAIT_LIMIT)
		write_register(port, NS16550_TRANSMITTER_HOLDING, byte);

	/* Lets the other processors send. */
	if (owned)
		__atomic_store_n(&port->output_lock, 0U, __ATOMIC_RELEASE);

	/* Restores interrupts only when they were on. */
	if (interrupts_enabled)
		kern_irq_enable();
}

/*
 * Gives a port the clock its divisor divides and the speed to report while
 * the speed cannot be read.
 */
void
drv_ns16550_line_init(
	struct drv_ns16550 *port,
	uint32_t clock_hz,
	uint32_t fallback_baud)
{
	/* Ignores a missing port. */
	if (port == NULL)
		return;

	/* Records what the board knows of the line, for the operations to use. */
	port->clock_hz = clock_hz;
	port->fallback_baud = fallback_baud;
}

/*
 * Maps one UART's registers from its node and fills the port.  A UART read
 * by interrupt needs one (need_interrupt); without it irq is 0.
 */
static int
map_uart(
	const struct drv_fdt *fdt,
	uint32_t node,
	bool busy_detect,
	bool need_interrupt,
	struct drv_ns16550 *port)
{
	uint64_t physical;
	uint64_t window;
	uint32_t shift;
	uint32_t width;
	uint32_t irq;
	uint32_t clock_hz;
	void *mapped;
	int clock_error;
	int error;

	/* Reads where the registers are; a missing size takes the whole window. */
	error = drv_fdt_reg(fdt, node, 0, &physical, &window);
	if (error != 0)
		return error;

	/* A tree that gives no size gets the whole window. */
	if (window == 0)
		window = NS16550_DEFAULT_WINDOW;

	/* Reads how far apart the registers are; one byte apart when unstated. */
	shift = read_cell_property(fdt, node, "reg-shift", 0, &error);
	if (error != 0)
		return error;

	/* Refuses a spacing wider than a 32-bit register's. */
	if (shift > 4)
		return EINVAL;

	/* Reads how wide an access is; a byte when unstated. */
	width = read_cell_property(fdt, node, "reg-io-width", 1, &error);
	if (error != 0)
		return error;

	/* Refuses a width the driver cannot access with. */
	if (width != 1 && width != 4)
		return EINVAL;

	/*
	 * Reads the clock the divisor divides; a tree that does not say, or says
	 * it unreadably, leaves the speed unchangeable rather than refusing the
	 * UART.
	 */
	clock_error = 0;
	clock_hz = read_cell_property(fdt, node, "clock-frequency", 0, &clock_error);
	if (clock_error != 0)
		clock_hz = 0;

	/* Reads the interrupt the UART raises at its controller. */
	irq = read_cell_property(fdt, node, "interrupts", 0, &error);
	if (error != 0)
		return error;

	/* A UART read by interrupt needs one. */
	if (need_interrupt && irq == 0)
		return ENOENT;

	/* Maps the registers, uncached as every device register is. */
	error = kern_device_map(physical, (size_t)window, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0)
		return error;

	/* Fills the port; input is started separately. */
	port->physical = physical;
	port->base = (uintptr_t)mapped;
	port->reg_shift = shift;
	port->io_width = width;
	port->irq = (int)irq;
	port->busy_detect = busy_detect;
	port->receive = NULL;
	port->input_started = false;
	port->output_lock = 0U;
	port->node = node;
	port->clock_hz = clock_hz;
	port->fallback_baud = 0U;
	port->baud = 0U;

	/* Succeeded: the UART's registers are reachable. */
	return 0;
}

/* Finds the first present node of a recognized UART. */
static int
find_uart(
	const struct drv_fdt *fdt,
	uint32_t *node,
	bool *busy_detect)
{
	uint32_t candidate;
	size_t index;
	bool present;
	bool found;
	int error;

	/* Looks for each recognized kind in turn. */
	found = false;
	for (index = 0;
	     index < sizeof(ns16550_compatibles) / sizeof(ns16550_compatibles[0]);
	     index++) {
		/* Walks the nodes of this kind until a present one is found. */
		candidate = DRV_FDT_NO_NODE;
		for (;;) {
			/* Finds the next node of this kind; none left moves to the next kind. */
			error = drv_fdt_find_compatible(fdt, ns16550_compatibles[index].name, candidate, &candidate);
			if (error == ENOENT)
				break;

			/* Reports a tree the search could not read. */
			if (error != 0)
				return error;

			/* Skips a node the tree marks as not present. */
			present = drv_fdt_node_enabled(fdt, candidate);
			if (!present)
				continue;

			/* Takes the first present UART of this kind. */
			found = true;
			break;
		}

		/* Stops at the first kind that has a present UART. */
		if (found)
			break;
	}

	/* The tree describes no present UART the driver knows. */
	if (!found)
		return ENOENT;

	/* Reports the node and whether it is a DesignWare UART. */
	*node = candidate;
	*busy_detect = ns16550_compatibles[index].busy_detect;

	/* Succeeded: the first present UART the driver knows. */
	return 0;
}

/* Reads the first cell of a property, or the fallback when it is absent. */
static uint32_t
read_cell_property(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *name,
	uint32_t fallback,
	int *error)
{
	const uint8_t *value;
	uint32_t length;
	uint32_t number;
	int lookup;

	/* Looks the property up. */
	*error = 0;
	lookup = drv_fdt_property(fdt, node, name, &value, &length);

	/* An absent property takes the fallback. */
	if (lookup == ENOENT)
		return fallback;

	/* Reports a tree the lookup could not read. */
	if (lookup != 0) {
		*error = lookup;
		return 0;
	}

	/* Refuses a value shorter than one cell. */
	if (length < 4) {
		*error = EINVAL;
		return 0;
	}

	/* Reads the first cell. */
	number = (uint32_t)drv_fdt_cells_value(value, 0, 1);

	/* Succeeded: the property's first cell. */
	return number;
}

/* Reads one register at its spacing and with the access width the UART needs. */
static uint32_t
read_register(
	const struct drv_ns16550 *port,
	unsigned number)
{
	uintptr_t address;
	uint32_t value;

	/* Places the register by the tree's spacing. */
	address = port->base + ((uintptr_t)number << port->reg_shift);

	/* Reads it as wide as the UART requires. */
	if (port->io_width == 4) {
		value = kern_mmio_read32((const volatile void *)address);
	} else {
		value = kern_mmio_read8((const volatile void *)address);
	}

	/* Succeeded: the register's value. */
	return value;
}

/* Writes one register at its spacing and with the access width the UART needs. */
static void
write_register(
	const struct drv_ns16550 *port,
	unsigned number,
	uint32_t value)
{
	uintptr_t address;

	/* Places the register by the tree's spacing. */
	address = port->base + ((uintptr_t)number << port->reg_shift);

	/* Writes it as wide as the UART requires. */
	if (port->io_width == 4) {
		kern_mmio_write32((volatile void *)address, value);
	} else {
		kern_mmio_write8((volatile void *)address, (uint8_t)value);
	}
}

/*
 * Takes what the receiver holds, at most one interrupt's worth, and hands
 * each byte, with the error the line reported for it, to the receiver when
 * deliver is set.
 *
 * The registers are read with the output lock held, because another
 * processor changing the divisor has the receiver's register showing the
 * divisor's low byte.  The bytes are kept aside and handed on after the
 * lock is let go, because the receiver may echo and an echo takes the lock
 * again.
 */
static void
drain_receiver(
	struct drv_ns16550 *port,
	bool deliver)
{
	uint8_t bytes[NS16550_DRAIN_LIMIT];
	enum tty_line_error errors[NS16550_DRAIN_LIMIT];
	bool interrupts_enabled;
	unsigned drained;
	unsigned count;
	uint32_t status;
	bool owned;

	/* Keeps the receiver's registers to this processor while they are read. */
	owned = lock_output(port, &interrupts_enabled);

	/* Takes each byte the receiver holds. */
	count = 0;
	for (drained = 0; drained < NS16550_DRAIN_LIMIT; drained++) {
		/* Stops once the receiver holds nothing. */
		status = read_register(port, NS16550_LINE_STATUS);
		if ((status & NS16550_STATUS_DATA_READY) == 0)
			break;

		/* Takes the byte, which also frees its place in the receiver, and what the line said of it. */
		errors[count] = receive_error(status);
		bytes[count] = (uint8_t)read_register(port, NS16550_RECEIVER_BUFFER);
		count++;
	}

	/* Lets the other processors at the registers. */
	unlock_output(port, owned, interrupts_enabled);

	/* Hands the bytes on, unless they are ones from before the start. */
	if (!deliver)
		return;

	/* Hands each byte on. */
	for (drained = 0; drained < count; drained++)
		port->receive(bytes[drained], errors[drained]);
}

/*
 * Serves the UART's interrupt: clears a DesignWare busy-detect condition,
 * hands the received bytes on and ends the interrupt.
 */
static void
uart_interrupt(
	int irq,
	kern_irq_ack_t acknowledge,
	void *argument)
{
	struct drv_ns16550 *port;
	uint32_t raw_identity;
	uint32_t identity;

	UNUSED_PARAMETER(irq);

	/* Finds the port the handler was installed for. */
	port = (struct drv_ns16550 *)argument;

	/*
	 * Reading the status register is what ends a busy-detect interrupt;
	 * left alone, it would be raised again for ever.
	 */
	raw_identity = read_register(port, NS16550_INTERRUPT_IDENTITY);
	identity = raw_identity & NS16550_IDENTITY_MASK;
	if (port->busy_detect && identity == DW_UART_IDENTITY_BUSY)
		(void)read_register(port, DW_UART_STATUS);

	/* Hands what arrived to the receiver. */
	drain_receiver(port, port->input_started);

	/* Ends the interrupt at its controller. */
	kern_irq_send_eoi(acknowledge);
}

/*
 * Takes the line from the other processors with interrupts off, for a
 * bounded time.  A holder that never lets go (one stopped on a fatal
 * error, or this processor interrupted by a fatal stop inside its
 * section) is waited for that long only.
 *
 * Returns whether this processor holds the line now; the caller passes
 * that and what is put in interrupts_enabled to unlock_output().
 */
static bool
lock_output(
	struct drv_ns16550 *port,
	bool *interrupts_enabled)
{
	unsigned previous;
	unsigned spins;
	bool owned;

	/* Keeps an interrupt from coming into the section. */
	*interrupts_enabled = kern_irq_disable();

	/* Waits a bounded time for the line. */
	owned = false;
	for (spins = 0; spins < NS16550_LOCK_SPIN_LIMIT; spins++) {
		/* Stops once this processor holds the line. */
		previous = __atomic_exchange_n(&port->output_lock, 1U, __ATOMIC_ACQUIRE);
		if (previous == 0U) {
			owned = true;
			break;
		}
	}

	/* Succeeded: whether the line is held. */
	return owned;
}

/* Lets the other processors have the line, and restores interrupts only when they were on. */
static void
unlock_output(
	struct drv_ns16550 *port,
	bool owned,
	bool interrupts_enabled)
{
	/* Lets the other processors at the line. */
	if (owned)
		__atomic_store_n(&port->output_lock, 0U, __ATOMIC_RELEASE);

	/* Restores interrupts only when they were on. */
	if (interrupts_enabled)
		kern_irq_enable();
}

/*
 * Waits a bounded time, by the clock and with interrupts off, for the
 * transmitter to send everything it holds.  Reports whether it did.
 */
static bool
wait_transmitter_empty(
	struct drv_ns16550 *port)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t status;

	/* Works out when the wait ends: the clock runs with interrupts off. */
	now = clock_ticks();
	deadline = now + kern_ms_to_ticks(NS16550_EMPTY_WAIT_MILLISECONDS);

	/* Looks at the transmitter until it is empty or the time is up. */
	for (;;) {
		/* Stops once the shift register and the holding register are both empty. */
		status = read_register(port, NS16550_LINE_STATUS);
		if ((status & NS16550_STATUS_TRANSMITTER_EMPTY) != 0)
			return true;

		/* Gives up when the time is up. */
		now = clock_ticks();
		if (now >= deadline)
			return false;
	}
}

/*
 * Brings a DesignWare UART to rest so that its line control register and
 * divisor can be written: the interrupts off, the transmitter empty, the
 * receiver looped back so that nothing arrives, and the FIFOs cleared
 * until the UART says it is not busy.  Reports whether it is at rest;
 * when it is not, everything is put back.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/8250/8250_dw.c
 * (dw8250_idle_enter: the interrupt enable register to zero, the
 * transmitter empty, loopback on, up to four rounds of clearing the FIFOs
 * and reading the busy bit, one received byte read and dropped, and the
 * busy bit read again).
 */
static bool
idle_enter(
	struct drv_ns16550 *port,
	struct ns16550_idle *idle)
{
	uint32_t status;
	uint32_t busy;
	unsigned attempt;
	bool empty;

	/* Silences the UART's interrupts while it is changed. */
	idle->interrupt_enable = read_register(port, NS16550_INTERRUPT_ENABLE);
	write_register(port, NS16550_INTERRUPT_ENABLE, 0U);

	/* Gives up, with nothing changed, when the transmitter does not empty. */
	empty = wait_transmitter_empty(port);
	if (!empty) {
		write_register(port, NS16550_INTERRUPT_ENABLE, idle->interrupt_enable);
		return false;
	}

	/* Loops the transmitter back so that no byte arrives while the FIFOs are cleared. */
	idle->modem_control = read_register(port, NS16550_MODEM_CONTROL);
	write_register(port, NS16550_MODEM_CONTROL, idle->modem_control | NS16550_MODEM_LOOPBACK);

	/* Clears the FIFOs until the UART is no longer busy, a few times at most. */
	for (attempt = 0; attempt < NS16550_IDLE_ATTEMPTS; attempt++) {
		/* Empties both FIFOs. */
		write_register(port, NS16550_FIFO_CONTROL, NS16550_FIFO_ENABLE);
		write_register(port, NS16550_FIFO_CONTROL, NS16550_FIFO_ENABLE | NS16550_FIFO_CLEAR);

		/* Stops once the UART is not busy. */
		busy = read_register(port, DW_UART_STATUS);
		if ((busy & DW_UART_STATUS_BUSY) == 0)
			break;
	}

	/* Drops a byte the receiver still holds. */
	status = read_register(port, NS16550_LINE_STATUS);
	if ((status & NS16550_STATUS_DATA_READY) != 0)
		(void)read_register(port, NS16550_RECEIVER_BUFFER);

	/* Gives up, with everything put back, when the UART is still busy. */
	busy = read_register(port, DW_UART_STATUS);
	if ((busy & DW_UART_STATUS_BUSY) != 0) {
		idle_exit(port, idle);
		return false;
	}

	/* Succeeded: the UART is at rest. */
	return true;
}

/*
 * Puts a DesignWare UART back to work: the FIFOs on and cleared, then the
 * modem control and interrupt enable registers as they were.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/8250/8250_dw.c
 * (dw8250_idle_exit restores the FIFO control, the modem control and the
 * interrupt enable registers).
 */
static void
idle_exit(
	struct drv_ns16550 *port,
	const struct ns16550_idle *idle)
{
	/* Turns the FIFOs back on, empty. */
	write_register(port, NS16550_FIFO_CONTROL, NS16550_FIFO_ENABLE | NS16550_FIFO_CLEAR);

	/* Takes the receiver off the loop and lets the interrupts through again. */
	write_register(port, NS16550_MODEM_CONTROL, idle->modem_control);
	write_register(port, NS16550_INTERRUPT_ENABLE, idle->interrupt_enable);
}

/*
 * Gets the line ready for a write of its line control register or
 * divisor.  A DesignWare UART is brought to rest; any other waits for the
 * transmitter to empty.  Reports whether the line may be written.
 */
static bool
begin_change(
	struct drv_ns16550 *port,
	struct ns16550_idle *idle)
{
	bool ready;

	/* A DesignWare UART ignores such writes while it is busy. */
	if (port->busy_detect) {
		ready = idle_enter(port, idle);
		return ready;
	}

	/* A 16550 only has to have sent what it holds. */
	ready = wait_transmitter_empty(port);

	/* Succeeded: whether the line may be written. */
	return ready;
}

/* Puts the line back to work after a change that begin_change() allowed. */
static void
end_change(
	struct drv_ns16550 *port,
	const struct ns16550_idle *idle)
{
	/* Only a DesignWare UART was brought to rest. */
	if (port->busy_detect)
		idle_exit(port, idle);
}

/*
 * Reads the line's settings from its registers.  The caller holds the
 * line, and has made the line ready if it is a DesignWare UART, since the
 * divisor is reached by writing the line control register.
 */
static void
read_line(
	struct drv_ns16550 *port,
	struct ns16550_line_state *state)
{
	uint32_t divisor_low;
	uint32_t divisor_high;
	uint32_t divisor;
	uint32_t fraction;
	uint64_t speed;
	uint32_t named;

	/* Decodes the line control register. */
	read_line_unlatched(port, state);

	/* Opens the divisor latch, reads the divisor's two bytes and closes it again. */
	write_register(port, NS16550_LINE_CONTROL, state->line_control | NS16550_LINE_LATCH_ACCESS);
	divisor_low = read_register(port, NS16550_DIVISOR_LOW) & 0xffU;
	divisor_high = read_register(port, NS16550_DIVISOR_HIGH) & 0xffU;
	write_register(port, NS16550_LINE_CONTROL, state->line_control);
	divisor = (divisor_high << 8) | divisor_low;

	/* A DesignWare UART may have a fraction, which the speed here does not include. */
	fraction = 0U;
	if (port->busy_detect) {
		if (port->io_width == 4) {
			fraction = kern_mmio_read32((const volatile void *)(port->base + DW_UART_FRACTION));
		} else {
			fraction = kern_mmio_read8((const volatile void *)(port->base + DW_UART_FRACTION));
		}
	}

	/* Names the speed the divisor gives, when the clock and the divisor allow it. */
	named = 0U;
	if (port->clock_hz != 0U && divisor != 0U && fraction == 0U) {
		speed = drv_uart_16550_baud(port->clock_hz, divisor);
		named = drv_uart_named_baud(speed);
	}

	/* Reports the speed when it is known, and the board's idea of it otherwise. */
	if (named != 0U) {
		state->baud_known = true;
		state->settings.baud = named;
		port->baud = named;
	} else {
		state->baud_known = false;
		state->settings.baud = fallback_speed(port);
	}
}

/*
 * Reads the line's settings but its speed, from the line control register
 * alone, which needs neither the divisor latch nor a quiet line.  The
 * speed is the last one known, or the board's idea of it.
 */
static void
read_line_unlatched(
	struct drv_ns16550 *port,
	struct ns16550_line_state *state)
{
	uint32_t line_control;

	/* Reads the line control register. */
	line_control = read_register(port, NS16550_LINE_CONTROL);
	state->line_control = line_control & ~NS16550_LINE_LATCH_ACCESS;

	/* The word length is the register's two low bits above five. */
	state->settings.char_bits = 5U + (line_control & NS16550_LINE_WORD_MASK);

	/* One stop bit, or two. */
	if ((line_control & NS16550_LINE_STOP_TWO) != 0) {
		state->settings.stop_bits = 2U;
	} else {
		state->settings.stop_bits = 1U;
	}

	/* The parity the register enables, and whether it is even. */
	if ((line_control & NS16550_LINE_PARITY) == 0) {
		state->settings.parity = TTY_LINE_PARITY_NONE;
	} else if ((line_control & NS16550_LINE_PARITY_EVEN) != 0) {
		state->settings.parity = TTY_LINE_PARITY_EVEN;
	} else {
		state->settings.parity = TTY_LINE_PARITY_ODD;
	}

	/* The speed is not read here; the last one known stands in for it. */
	state->baud_known = false;
	state->settings.baud = port->baud;
	if (state->settings.baud == 0U)
		state->settings.baud = fallback_speed(port);
}

/*
 * Works out the line control register a change asks for: the items the
 * wanted settings name and the register can hold are taken from them, and
 * everything else, the break and stick parity bits included, stays as it
 * is.  The items it took are put in attempted.
 */
static uint32_t
build_line_control(
	const struct ns16550_line_state *before,
	const struct tty_line_settings *wanted,
	unsigned items,
	unsigned *attempted)
{
	uint32_t line_control;
	uint32_t kept;

	/* Starts from the bits that are not an item: break and stick parity. */
	kept = NS16550_LINE_BREAK | NS16550_LINE_PARITY_STICK;
	line_control = before->line_control & kept;
	*attempted = 0U;

	/* The word length: the five to eight bits the register holds. */
	if ((items & TTY_LINE_ITEM_CHAR_BITS) != 0 && wanted->char_bits >= 5U && wanted->char_bits <= 8U) {
		line_control |= NS16550_LINE_WORD_5 + (wanted->char_bits - 5U);
		*attempted |= TTY_LINE_ITEM_CHAR_BITS;
	} else {
		line_control |= before->line_control & NS16550_LINE_WORD_MASK;
	}

	/* The stop bits: one, or two. */
	if ((items & TTY_LINE_ITEM_STOP_BITS) != 0 && (wanted->stop_bits == 1U || wanted->stop_bits == 2U)) {
		if (wanted->stop_bits == 2U)
			line_control |= NS16550_LINE_STOP_TWO;

		/* Records that the stop bits were taken. */
		*attempted |= TTY_LINE_ITEM_STOP_BITS;
	} else {
		line_control |= before->line_control & NS16550_LINE_STOP_TWO;
	}

	/* The parity: none, even or odd. */
	if ((items & TTY_LINE_ITEM_PARITY) != 0) {
		if (wanted->parity == TTY_LINE_PARITY_EVEN) {
			line_control |= NS16550_LINE_PARITY | NS16550_LINE_PARITY_EVEN;
		} else if (wanted->parity == TTY_LINE_PARITY_ODD) {
			line_control |= NS16550_LINE_PARITY;
		}

		/* Records that the parity was taken. */
		*attempted |= TTY_LINE_ITEM_PARITY;
	} else {
		line_control |= before->line_control & (NS16550_LINE_PARITY | NS16550_LINE_PARITY_EVEN);
	}

	/* Succeeded: the register's new value. */
	return line_control;
}

/*
 * Writes the line control register, and the divisor when the speed
 * changes: the latch is opened by the register's top bit, the divisor's
 * low byte then high byte are written, and the register's new value
 * closes the latch.  A latch that did not open (a busy DesignWare UART
 * ignored the write) leaves the divisor alone.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/8250/8250_port.c
 * (serial8250_do_set_divisor and serial8250_do_set_termios write the line
 * control register with the latch bit, the divisor's two bytes, and then
 * the line control register).
 */
static void
write_line(
	struct drv_ns16550 *port,
	uint32_t line_control,
	bool change_baud,
	uint32_t divisor)
{
	uint32_t readback;

	/* Without a new speed only the framing is written. */
	if (!change_baud) {
		write_register(port, NS16550_LINE_CONTROL, line_control);
		return;
	}

	/* Opens the divisor latch together with the new framing. */
	write_register(port, NS16550_LINE_CONTROL, line_control | NS16550_LINE_LATCH_ACCESS);

	/* A latch that did not open leaves the divisor registers showing data: the speed stays. */
	readback = read_register(port, NS16550_LINE_CONTROL);
	if ((readback & NS16550_LINE_LATCH_ACCESS) == 0) {
		write_register(port, NS16550_LINE_CONTROL, line_control);
		return;
	}

	/* Writes the divisor's low byte, then its high byte. */
	write_register(port, NS16550_DIVISOR_LOW, divisor & 0xffU);
	write_register(port, NS16550_DIVISOR_HIGH, (divisor >> 8) & 0xffU);

	/* Closes the latch with the new framing. */
	write_register(port, NS16550_LINE_CONTROL, line_control);
}

/*
 * Raises or drops the line's break, a bit of the line control register,
 * with the line held and, for a DesignWare UART, at rest.
 */
static void
set_break(
	struct drv_ns16550 *port,
	bool on)
{
	struct ns16550_idle idle;
	bool interrupts_enabled;
	uint32_t line_control;
	bool owned;
	bool ready;

	/* Keeps the line to this processor while the register is changed. */
	owned = lock_output(port, &interrupts_enabled);

	/* Gets the line ready. */
	ready = begin_change(port, &idle);

	/*
	 * Raises the break only on a line that is ready, but always tries to
	 * drop it, so that a line that was busy then does not stay in a break.
	 */
	if (ready || !on) {
		/* Sets or clears the break bit and nothing else. */
		line_control = read_register(port, NS16550_LINE_CONTROL);
		if (on) {
			line_control |= NS16550_LINE_BREAK;
		} else {
			line_control &= ~NS16550_LINE_BREAK;
		}

		/* Writes the register back. */
		write_register(port, NS16550_LINE_CONTROL, line_control);
	}

	/* Puts the line back to work. */
	if (ready)
		end_change(port, &idle);

	/* Lets the other processors at the line. */
	unlock_output(port, owned, interrupts_enabled);
}

/* Names the error a line status says the byte just received carried. */
static enum tty_line_error
receive_error(
	uint32_t status)
{
	/* A break is reported before the parity and framing errors it also causes. */
	if ((status & NS16550_STATUS_BREAK) != 0)
		return TTY_LINE_ERROR_BREAK;

	/* Names a parity error. */
	if ((status & NS16550_STATUS_PARITY_ERROR) != 0)
		return TTY_LINE_ERROR_PARITY;

	/* Names a framing error. */
	if ((status & NS16550_STATUS_FRAMING_ERROR) != 0)
		return TTY_LINE_ERROR_FRAMING;

	/* Names an overrun. */
	if ((status & NS16550_STATUS_OVERRUN) != 0)
		return TTY_LINE_ERROR_OVERRUN;

	/* Succeeded: the byte came in clean. */
	return TTY_LINE_ERROR_NONE;
}

/* Reports the speed a board that does not know the line's gives, never zero. */
static uint32_t
fallback_speed(
	const struct drv_ns16550 *port)
{
	/* A board that gave none gets the default. */
	if (port->fallback_baud == 0U)
		return DRV_UART_BAUD_DEFAULT;

	/* Succeeded: the board's idea of the speed. */
	return port->fallback_baud;
}

/*
 * Reads the console line's settings from the hardware.
 */
static void
line_get(
	void *line,
	struct tty_line_settings *actual)
{
	struct drv_ns16550 *port;
	struct ns16550_line_state state;
	struct ns16550_idle idle;
	bool interrupts_enabled;
	bool owned;
	bool ready;

	/* Finds the port the line is. */
	port = (struct drv_ns16550 *)line;

	/* Keeps the line to this processor while the divisor latch is opened. */
	owned = lock_output(port, &interrupts_enabled);

	/* Gets the line ready; one that cannot be left alone is read without its divisor. */
	ready = begin_change(port, &idle);
	if (ready) {
		read_line(port, &state);
		end_change(port, &idle);
	} else {
		read_line_unlatched(port, &state);
	}

	/* Lets the other processors at the line. */
	unlock_output(port, owned, interrupts_enabled);

	/* Reports the settings. */
	*actual = state.settings;
}

/*
 * Changes the line's items, once the transmitter has sent what it holds.
 */
static unsigned
line_set(
	void *line,
	const struct tty_line_settings *wanted,
	unsigned items,
	struct tty_line_settings *actual)
{
	struct drv_ns16550 *port;
	struct ns16550_line_state before;
	struct ns16550_line_state after;
	struct ns16550_idle idle;
	bool interrupts_enabled;
	uint32_t line_control;
	uint32_t divisor;
	unsigned attempted;
	unsigned changed;
	bool change_baud;
	bool owned;
	bool ready;

	/* Finds the port the line is. */
	port = (struct drv_ns16550 *)line;

	/* Lets the transmitter send what the terminal wrote, sleeping while it does; a timeout is caught below. */
	(void)line_drain(port);

	/* Keeps the line to this processor while it is changed. */
	owned = lock_output(port, &interrupts_enabled);

	/* Changes nothing when the line could not be had. */
	if (!owned) {
		read_line_unlatched(port, &after);
		unlock_output(port, owned, interrupts_enabled);
		*actual = after.settings;
		return 0U;
	}

	/* Changes nothing when the transmitter does not empty in time, or a busy UART does not rest. */
	ready = begin_change(port, &idle);
	if (!ready) {
		read_line_unlatched(port, &after);
		unlock_output(port, owned, interrupts_enabled);
		*actual = after.settings;
		return 0U;
	}

	/* Reads what the line is now. */
	read_line(port, &before);

	/* Works out the framing the change asks for. */
	line_control = build_line_control(&before, wanted, items, &attempted);

	/* A speed is changed only when the line's own speed is known and the clock gives the one asked for. */
	change_baud = false;
	divisor = 0U;
	if ((items & TTY_LINE_ITEM_BAUD) != 0 && before.baud_known) {
		divisor = drv_uart_16550_divisor(port->clock_hz, wanted->baud);
		if (divisor != 0U) {
			change_baud = true;
			attempted |= TTY_LINE_ITEM_BAUD;
		}
	}

	/* Writes the change. */
	write_line(port, line_control, change_baud, divisor);

	/* Reads what the line is now, whatever the writes did. */
	read_line(port, &after);

	/* Puts the line back to work and lets the other processors at it. */
	end_change(port, &idle);
	unlock_output(port, owned, interrupts_enabled);

	/* Reports every item as the hardware has it. */
	*actual = after.settings;

	/* Counts the items asked for and taken whose value the hardware now has. */
	changed = 0U;
	if ((attempted & TTY_LINE_ITEM_CHAR_BITS) != 0 && after.settings.char_bits == wanted->char_bits)
		changed |= TTY_LINE_ITEM_CHAR_BITS;

	/* Counts the stop bits when taken. */
	if ((attempted & TTY_LINE_ITEM_STOP_BITS) != 0 && after.settings.stop_bits == wanted->stop_bits)
		changed |= TTY_LINE_ITEM_STOP_BITS;

	/* Names a parity error. */
	if ((attempted & TTY_LINE_ITEM_PARITY) != 0 && after.settings.parity == wanted->parity)
		changed |= TTY_LINE_ITEM_PARITY;

	/* Counts the speed when taken. */
	if ((attempted & TTY_LINE_ITEM_BAUD) != 0 && after.baud_known && after.settings.baud == wanted->baud)
		changed |= TTY_LINE_ITEM_BAUD;

	/* Succeeded: the items that changed. */
	return changed;
}

/*
 * Raises or drops DTR and RTS, leaving the other modem control bits as
 * they are (OUT2 gates the interrupt line on some boards).
 */
static void
line_modem(
	void *line,
	int assert)
{
	struct drv_ns16550 *port;
	bool interrupts_enabled;
	uint32_t modem_control;
	bool owned;

	/* Finds the port the line is. */
	port = (struct drv_ns16550 *)line;

	/* Keeps the line to this processor while the register is changed. */
	owned = lock_output(port, &interrupts_enabled);

	/* Raises or drops the two lines. */
	modem_control = read_register(port, NS16550_MODEM_CONTROL);
	if (assert != 0) {
		modem_control |= NS16550_MODEM_DTR | NS16550_MODEM_RTS;
	} else {
		modem_control &= ~(NS16550_MODEM_DTR | NS16550_MODEM_RTS);
	}

	/* Writes the modem control register back. */
	write_register(port, NS16550_MODEM_CONTROL, modem_control);

	/* Lets the other processors at the line. */
	unlock_output(port, owned, interrupts_enabled);
}

/*
 * Holds the line in a break for about the given time, sleeping while it
 * lasts.  What the kernel writes to the console meanwhile is lost.
 */
static void
line_send_break(
	void *line,
	unsigned milliseconds)
{
	struct drv_ns16550 *port;

	/* Finds the port the line is. */
	port = (struct drv_ns16550 *)line;

	/* Starts the break. */
	set_break(port, true);

	/* Lets the break last, with the line and interrupts free. */
	kern_usleep_range(milliseconds * 1000U, milliseconds * 1000U + NS16550_BREAK_SLACK_MICROSECONDS);

	/* Ends the break. */
	set_break(port, false);
}

/*
 * Waits, sleeping, for the transmitter to send what it holds, for as long
 * as a full FIFO takes at the line's speed.
 */
static int
line_drain(
	void *line)
{
	struct drv_ns16550 *port;
	uint64_t deadline;
	uint64_t now;
	unsigned milliseconds;
	uint32_t status;
	uint32_t speed;
	bool emptied;

	/* Finds the port the line is. */
	port = (struct drv_ns16550 *)line;

	/* Works out how long a full FIFO takes at the speed the line last had. */
	speed = port->baud;
	if (speed == 0U)
		speed = fallback_speed(port);

	/* Works out how long a full FIFO takes at that speed. */
	milliseconds = drv_uart_drain_milliseconds(speed, NS16550_FIFO_DEPTH);
	now = clock_ticks();
	deadline = now + kern_ms_to_ticks(milliseconds);

	/* Looks at the transmitter, sleeping a tick between looks, until it is empty or the time is up. */
	emptied = false;
	for (;;) {
		/* Stops once the shift register and the holding register are both empty. */
		status = read_register(port, NS16550_LINE_STATUS);
		if ((status & NS16550_STATUS_TRANSMITTER_EMPTY) != 0) {
			emptied = true;
			break;
		}

		/* Gives up when the time is up. */
		now = clock_ticks();
		if (now >= deadline)
			break;

		/* Lets other work run until the next look. */
		kern_thread_sleep_until(now + NS16550_DRAIN_SLEEP_TICKS);
	}

	/* Reports a transmitter that did not empty. */
	if (!emptied)
		return ETIMEDOUT;

	/* Succeeded: the transmitter is empty. */
	return 0;
}

/* Sends one byte for the terminal's flow control, by the polled path. */
static void
line_send_control(
	void *line,
	uint8_t byte)
{
	struct drv_ns16550 *port;

	/* Finds the port the line is. */
	port = (struct drv_ns16550 *)line;

	/* Sends it the way the console's characters go: never sleeping. */
	drv_ns16550_putc_polled(port, byte);
}

/*
 * Finds the node /chosen/stdout-path names: a path, or an alias that the
 * /aliases node resolves to one; the line's options after a colon are not
 * part of the name.
 */
static int
console_node(
	const struct drv_fdt *fdt,
	uint32_t *node)
{
	char alias[NS16550_ALIAS_MAX];
	const char *colon;
	const char *path;
	uint32_t aliases;
	uint32_t chosen;
	uint32_t length;
	int error;

	/* Finds the node that carries the firmware's choices. */
	error = find_path(fdt, "/chosen", 7U, &chosen);
	if (error != 0)
		return error;

	/* Reads the console's name, the standard property first. */
	error = string_property(fdt, chosen, "stdout-path", &path, &length);
	if (error == ENOENT)
		error = string_property(fdt, chosen, "linux,stdout-path", &path, &length);
	if (error != 0)
		return error;

	/* Drops the line's options after a colon. */
	colon = kern_memchr(path, ':', length);
	if (colon != NULL)
		length = (uint32_t)(colon - path);

	/* A path names the node itself. */
	if (length != 0U && path[0] == '/') {
		error = find_path(fdt, path, length, node);
		if (error != 0)
			return error;

		/* Succeeded: the node the path names. */
		return 0;
	}

	/* An alias name too short or too long to be looked up has no entry. */
	if (length == 0U || length >= NS16550_ALIAS_MAX)
		return ENOENT;

	/* The alias as a terminated property name. */
	kern_memcpy(alias, path, length);
	alias[length] = '\0';

	/* Finds the node that resolves aliases. */
	error = find_path(fdt, "/aliases", 8U, &aliases);
	if (error != 0)
		return error;

	/* Reads the path the alias stands for, which must be absolute. */
	error = string_property(fdt, aliases, alias, &path, &length);
	if (error != 0)
		return error;
	if (length == 0U || path[0] != '/')
		return ENOENT;

	/* Finds the node at that path. */
	error = find_path(fdt, path, length, node);
	if (error != 0)
		return error;

	/* Succeeded: the node the alias names. */
	return 0;
}

/* Reports whether a node is a UART the driver knows, and whether it is a DesignWare one. */
static int
node_kind(
	const struct drv_fdt *fdt,
	uint32_t node,
	bool *busy_detect)
{
	uint32_t candidate;
	size_t index;
	int error;

	/* Looks for the node among the nodes of each recognized kind in turn. */
	for (index = 0;
	     index < sizeof(ns16550_compatibles) / sizeof(ns16550_compatibles[0]);
	     index++) {
		/* Walks the nodes of this kind. */
		candidate = DRV_FDT_NO_NODE;
		for (;;) {
			/* Finds the next node of this kind; none left moves to the next kind. */
			error = drv_fdt_find_compatible(fdt, ns16550_compatibles[index].name, candidate, &candidate);
			if (error == ENOENT)
				break;

			/* Reports a tree the search could not read. */
			if (error != 0)
				return error;

			/* The node is of this kind. */
			if (candidate == node) {
				*busy_detect = ns16550_compatibles[index].busy_detect;
				return 0;
			}
		}
	}

	/* The node is no UART the driver knows. */
	return ENOENT;
}

/* Finds the node at an absolute path of length bytes. */
static int
find_path(
	const struct drv_fdt *fdt,
	const char *path,
	uint32_t length,
	uint32_t *node)
{
	uint32_t current;
	uint32_t start;
	uint32_t end;
	int error;

	/* The walk starts at the root. */
	error = root_node(fdt, &current);
	if (error != 0)
		return error;

	/* Steps down one component at a time. */
	start = 0;
	while (start < length) {
		/* Skips the separators before a component; a path may end in one. */
		if (path[start] == '/') {
			start++;
			continue;
		}

		/* The component runs to the next separator or the end. */
		end = start;
		while (end < length && path[end] != '/')
			end++;

		/* Finds the child of that name. */
		error = find_child(fdt, current, path + start, end - start, &current);
		if (error != 0)
			return error;
		start = end;
	}

	/* Succeeded: the node at the path. */
	*node = current;
	return 0;
}

/*
 * Finds a node's child by one path component of length bytes: its whole
 * name, or, for a component without a unit address, the name before the
 * at sign.
 */
static int
find_child(
	const struct drv_fdt *fdt,
	uint32_t parent,
	const char *component,
	uint32_t length,
	uint32_t *child)
{
	const char *name;
	const void *unit;
	uint32_t name_length;
	uint32_t candidate;
	int compared;
	int error;

	/* Says whether the component carries a unit address of its own. */
	unit = kern_memchr(component, '@', length);

	/* Looks at each child in turn. */
	candidate = DRV_FDT_NO_NODE;
	for (;;) {
		/* Takes the next child; none left means no such child. */
		error = drv_fdt_child(fdt, parent, candidate, &candidate);
		if (error != 0)
			return error;

		/* Reads the child's name. */
		error = node_name(fdt, candidate, &name, &name_length);
		if (error != 0)
			return error;

		/* A child shorter than the component cannot match. */
		if (name_length < length)
			continue;

		/* The component's bytes begin the name. */
		compared = kern_memcmp(name, component, length);
		if (compared != 0)
			continue;

		/* The whole name matches. */
		if (name_length == length)
			break;

		/* A component without a unit address matches the name before its at sign. */
		if (unit == NULL && name[length] == '@')
			break;
	}

	/* Succeeded: the child the component names. */
	*child = candidate;
	return 0;
}

/* Finds the root node: the first node of the structure block, after any no-operation tokens. */
static int
root_node(
	const struct drv_fdt *fdt,
	uint32_t *node)
{
	uint32_t offset;
	uint32_t end;
	uint32_t token;

	/* Reads the tokens of the structure block from its start. */
	offset = fdt->structure_offset;
	end = fdt->structure_offset + fdt->structure_size;
	while (end - offset >= 4U) {
		/* Takes the token at the walk's position. */
		token = blob_be32(fdt->blob + offset);

		/* Passes over a no-operation token. */
		if (token == NS16550_FDT_NOP) {
			offset += 4U;
			continue;
		}

		/* The first node is the root. */
		if (token == NS16550_FDT_BEGIN_NODE) {
			*node = offset;
			return 0;
		}

		/* Anything else before the root is a broken tree. */
		return EINVAL;
	}

	/* A structure block without a node is a broken tree. */
	return EINVAL;
}

/* Reads a node's name, which follows its begin-node token, terminated inside the structure block. */
static int
node_name(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char **name,
	uint32_t *length)
{
	uint32_t start;
	uint32_t end;
	size_t found;

	/* Refuses a node outside the structure block. */
	end = fdt->structure_offset + fdt->structure_size;
	if (node < fdt->structure_offset || node > end)
		return EINVAL;
	if (end - node < 4U)
		return EINVAL;

	/* The name starts after the token and must end before the block does. */
	start = node + 4U;
	found = kern_strnlen((const char *)fdt->blob + start, end - start);
	if (found >= end - start)
		return EINVAL;

	/* Succeeded: the node's name. */
	*name = (const char *)fdt->blob + start;
	*length = (uint32_t)found;
	return 0;
}

/* Reads a property holding a terminated string, reporting the string's length. */
static int
string_property(
	const struct drv_fdt *fdt,
	uint32_t node,
	const char *name,
	const char **string,
	uint32_t *length)
{
	const uint8_t *value;
	uint32_t size;
	size_t found;
	int error;

	/* Looks the property up; an absent one reports ENOENT. */
	error = drv_fdt_property(fdt, node, name, &value, &size);
	if (error != 0)
		return error;

	/* Refuses a value that is not a terminated string. */
	found = kern_strnlen((const char *)value, size);
	if (found >= size)
		return EINVAL;

	/* Succeeded: the string and its length. */
	*string = (const char *)value;
	*length = (uint32_t)found;
	return 0;
}

/* Reads one big-endian word of the blob. */
static uint32_t
blob_be32(
	const uint8_t *bytes)
{
	uint32_t value;

	/* The most significant byte comes first. */
	value = ((uint32_t)bytes[0] << 24) |
	    ((uint32_t)bytes[1] << 16) |
	    ((uint32_t)bytes[2] << 8) |
	    (uint32_t)bytes[3];

	/* Succeeded: the word's value. */
	return value;
}
