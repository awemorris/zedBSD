/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The receiving side and the polled sending side of an ARM PrimeCell UART
 * (PL011) behind a GIC.
 *
 * The device tree says where the registers are, which GIC interrupt the
 * UART raises and, through its first clock, the rate the divisor divides.
 * The line's speed, framing and enables are the hardware layer's until the
 * UART is registered as the console's line; from then on the terminal may
 * change the speed, the framing and the modem lines, and the driver
 * writes the divisor, the line control and control registers for it.  It
 * writes the interrupt mask, the interrupt clear register and, to send a
 * byte, the data register.
 *
 * Reading is by interrupt: a received character and the receive timeout
 * (a character that waits in the FIFO below its trigger level) both raise
 * it.  The handler clears what it is about to serve, then drains what the
 * receiver holds, a bounded number of bytes per interrupt, and hands each
 * byte to the receiver function its starter gave.  A byte that arrives
 * after the drain raises the interrupt again.
 *
 * Sending is by polling, so that the console may write from an interrupt
 * and on a fatal stop; one byte is sent at a time under a lock the sender
 * takes for a bounded time.
 *
 * Values referenced: ARM DDI 0183G, PrimeCell UART (PL011) Technical
 * Reference Manual (UARTDR 0x000, UARTFR 0x018 and its RXFE bit 4 and
 * TXFF bit 5,
 * UARTIMSC 0x038, UARTICR 0x044; the receive interrupt bit 4 and the
 * receive timeout bit 5 of the mask and clear registers, and the eleven
 * interrupt bits 0 to 10); the binding "arm,pl011" and the GIC's
 * three-cell interrupt specifier (type, number, flags; type 0 a shared
 * peripheral interrupt numbered from 32, type 1 a private one numbered
 * from 16) of the Linux v6.12 device tree bindings
 * (serial/pl011.yaml, interrupt-controller/arm,gic.yaml).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/serial/pl011.h>

#include <drivers/generic/fdt.h>
#include <drivers/serial/uart-line.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/irq.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/tty.h>
#include <uapi/errno.h>

/* The registers the driver uses, by their offsets. */
#define PL011_DATA		0x000U
#define PL011_FLAGS		0x018U
#define PL011_INTERRUPT_MASK	0x038U
#define PL011_INTERRUPT_CLEAR	0x044U

/* The flag register's bits that say the receiver holds nothing and the transmitter is full. */
#define PL011_FLAGS_RX_EMPTY	0x010U
#define PL011_FLAGS_TX_FULL	0x020U

/* The receive and receive-timeout interrupts, and every interrupt the UART has. */
#define PL011_INTERRUPT_RX	0x010U
#define PL011_INTERRUPT_RX_TIMEOUT 0x020U
#define PL011_INTERRUPT_ALL	0x7ffU

/* The received character in the data register, below its error bits. */
#define PL011_DATA_CHARACTER	0x0ffU

/* The GIC's interrupt specifier: its three cells, and where each type's numbers start. */
#define PL011_GIC_CELLS		3U
#define PL011_GIC_TYPE_SHARED	0U
#define PL011_GIC_TYPE_PRIVATE	1U
#define PL011_GIC_FIRST_SHARED	32U
#define PL011_GIC_FIRST_PRIVATE	16U

/*
 * How many bytes one interrupt takes.  A line that never stops delivering
 * must not keep the processor in the handler for ever; what is left raises
 * the interrupt again.
 */
#define PL011_DRAIN_LIMIT	64U

/* How much address space the registers take when the tree gives no size. */
#define PL011_DEFAULT_WINDOW	0x1000U

/*
 * How many times a sender reads the flags for room in the transmitter
 * before it drops the byte, and how many times it tries for the line
 * before it sends without it (a holder that stopped on a fatal error never
 * lets go).
 */
#define PL011_TRANSMIT_WAIT_LIMIT	100000U
#define PL011_LOCK_SPIN_LIMIT		1000000U

/* Marks a parameter the interrupt handler's signature carries but the driver does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * The registers the line operations use besides those above, and the bits
 * of them: the divisor's integer and fraction parts, the line control
 * register and the control register, the flags that say the transmitter
 * is busy or empty, and the error bits above a received character.
 *
 * Values referenced: ARM DDI 0183G, PrimeCell UART (PL011) Technical
 * Reference Manual (UARTIBRD 0x024, UARTFBRD 0x028, UARTLCR_H 0x02c and
 * UARTCR 0x030; UARTFR BUSY bit 3 and TXFE bit 7; UARTLCR_H BRK bit 0,
 * PEN bit 1, EPS bit 2, STP2 bit 3, FEN bit 4, WLEN bits 6:5, SPS bit 7;
 * UARTCR UARTEN bit 0, DTR bit 10, RTS bit 11; UARTDR FE bit 8, PE bit 9,
 * BE bit 10, OE bit 11).
 */
#define PL011_INTEGER_DIVISOR	0x024U
#define PL011_FRACTION_DIVISOR	0x028U
#define PL011_LINE_CONTROL	0x02cU
#define PL011_CONTROL		0x030U
#define PL011_FLAGS_BUSY	0x008U
#define PL011_FLAGS_TX_EMPTY	0x080U
#define PL011_LINE_BREAK	0x001U
#define PL011_LINE_PARITY	0x002U
#define PL011_LINE_PARITY_EVEN	0x004U
#define PL011_LINE_STOP_TWO	0x008U
#define PL011_LINE_FIFO		0x010U
#define PL011_LINE_WORD_SHIFT	5U
#define PL011_LINE_WORD_MASK	0x060U
#define PL011_LINE_STICK	0x080U
#define PL011_CONTROL_ENABLE	0x001U
#define PL011_CONTROL_DTR	0x400U
#define PL011_CONTROL_RTS	0x800U
#define PL011_DATA_FRAMING	0x100U
#define PL011_DATA_PARITY	0x200U
#define PL011_DATA_BREAK	0x400U
#define PL011_DATA_OVERRUN	0x800U

/*
 * How the divisor registers hold the divisor: the fraction in the low six
 * bits of the divisor and the integer part above them.
 *
 * Values referenced: ARM DDI 0183G, PrimeCell UART (PL011) Technical
 * Reference Manual (UARTFBRD is six bits wide).
 */
#define PL011_FRACTION_BITS	6U
#define PL011_FRACTION_MASK	0x03fU

/*
 * How long the line operations wait with interrupts off for the
 * transmitter to empty and, after the UART is disabled, to stop being
 * busy; and how deep a FIFO a drain has to wait out.
 *
 * Procedure referenced: FreeBSD 15.0 sys/dev/uart/uart_dev_pl011.c (the
 * line is changed with the UART disabled, after its transmitter has
 * finished).
 */
#define PL011_EMPTY_WAIT_MILLISECONDS	5U
#define PL011_BUSY_WAIT_MICROSECONDS	1000U
#define PL011_FIFO_DEPTH		32U

/* How long a drain sleeps between two looks at the transmitter, in ticks. */
#define PL011_DRAIN_SLEEP_TICKS		1U

/* How much longer than asked a break may last: the sleep's slack, in microseconds. */
#define PL011_BREAK_SLACK_MICROSECONDS	10000U

/*
 * What one look at the line's registers found: the settings as the
 * terminal sees them, the registers that hold them, and whether the speed
 * could be worked out from the divisor.
 */
struct pl011_line_state {
	struct tty_line_settings settings;
	uint32_t line_control;
	uint32_t control;
	bool baud_known;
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
const struct tty_line_ops drv_pl011_line_ops = {
	.get = line_get,
	.set = line_set,
	.modem = line_modem,
	.send_break = line_send_break,
	.drain = line_drain,
	.send_control = line_send_control
};

static int find_uart(const struct drv_fdt *fdt, uint32_t *node);
static int read_interrupt(const struct drv_fdt *fdt, uint32_t node, int *irq);
static uint32_t read_register(const struct drv_pl011 *port, uint32_t offset);
static void write_register(const struct drv_pl011 *port, uint32_t offset, uint32_t value);
static void drain_receiver(struct drv_pl011 *port, bool deliver);
static void uart_interrupt(int irq, kern_irq_ack_t acknowledge, void *argument);
static uint32_t read_clock_frequency(const struct drv_fdt *fdt, uint32_t node);
static bool lock_output(struct drv_pl011 *port, bool *interrupts_enabled);
static void unlock_output(struct drv_pl011 *port, bool owned, bool interrupts_enabled);
static bool wait_flags(struct drv_pl011 *port, uint32_t want, uint32_t clear, uint64_t ticks);
static void read_line(struct drv_pl011 *port, struct pl011_line_state *state);
static uint32_t fallback_speed(const struct drv_pl011 *port);
static uint32_t build_line_control(const struct pl011_line_state *before, const struct tty_line_settings *wanted, unsigned items, unsigned *attempted);
static void set_break(struct drv_pl011 *port, bool on);

/*
 * Finds the first present PL011 the device tree describes and maps it.
 */
int
drv_pl011_probe(
	const struct drv_fdt *fdt,
	struct drv_pl011 *port)
{
	uint32_t node;
	uint64_t physical;
	uint64_t window;
	void *mapped;
	int irq;
	int error;

	/* Refuses a missing tree or result. */
	if (fdt == NULL || port == NULL)
		return EINVAL;

	/* Finds the UART's node. */
	error = find_uart(fdt, &node);
	if (error != 0)
		return error;

	/* Reads where the registers are; a missing size takes the whole window. */
	error = drv_fdt_reg(fdt, node, 0, &physical, &window);
	if (error != 0)
		return error;

	/* A tree that gives no size gets the whole window. */
	if (window == 0)
		window = PL011_DEFAULT_WINDOW;

	/* Reads the GIC interrupt the UART raises. */
	error = read_interrupt(fdt, node, &irq);
	if (error != 0)
		return error;

	/* Maps the registers, uncached as every device register is. */
	error = kern_device_map(physical, (size_t)window, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0)
		return error;

	/* Fills the port; input is started separately. */
	port->physical = physical;
	port->base = (uintptr_t)mapped;
	port->irq = irq;
	port->receive = NULL;
	port->input_started = false;
	port->output_lock = 0;

	/* Reads the clock the divisor divides; the board may give a better one later. */
	port->clock_hz = read_clock_frequency(fdt, node);
	port->fallback_baud = 0U;

	/* Succeeded: the UART's registers are reachable. */
	return 0;
}

/*
 * Starts taking received bytes by interrupt.
 */
int
drv_pl011_start_input(
	struct drv_pl011 *port,
	drv_pl011_receive_t receive)
{
	uint32_t mask;
	int error;

	/* Refuses a missing port or receiver, and a second start. */
	if (port == NULL || receive == NULL)
		return EINVAL;
	if (port->input_started)
		return EBUSY;

	/* Installs the handler; the interrupt stays masked until the end. */
	error = kern_irq_register(port->irq, uart_interrupt, port);
	if (error != 0)
		return error;

	/*
	 * Drops what the line carried before anything could read it, and
	 * whatever interrupt it left raised: the first byte the reader sees
	 * must be the first one typed to it.
	 */
	drain_receiver(port, false);
	write_register(port, PL011_INTERRUPT_CLEAR, PL011_INTERRUPT_ALL);

	/*
	 * Publishes the receiver before the interrupt can run: the handler
	 * delivers only once input_started is set.
	 */
	port->receive = receive;
	port->input_started = true;

	/* Has the UART raise its interrupt for a received character and for one left waiting. */
	mask = read_register(port, PL011_INTERRUPT_MASK);
	mask |= PL011_INTERRUPT_RX | PL011_INTERRUPT_RX_TIMEOUT;
	write_register(port, PL011_INTERRUPT_MASK, mask);

	/* Lets the interrupt through to the handler. */
	kern_irq_unmask(port->irq);

	/* Succeeded: received bytes go to the receiver. */
	return 0;
}

/*
 * Sends one byte once the transmitter has room, or drops it.
 *
 * Interrupts stay off and the other processors are kept out for a bounded
 * time, and the function never sleeps, so the console may use it from an
 * interrupt and on a fatal stop.
 */
void
drv_pl011_putc_polled(
	struct drv_pl011 *port,
	uint8_t byte)
{
	bool interrupts_enabled;
	unsigned previous;
	unsigned spins;
	unsigned waited;
	uint32_t flags;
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
	for (spins = 0; spins < PL011_LOCK_SPIN_LIMIT; spins++) {
		/* Stops once this processor holds the line. */
		previous = __atomic_exchange_n(&port->output_lock, 1U, __ATOMIC_ACQUIRE);
		if (previous == 0U) {
			owned = true;
			break;
		}
	}

	/* Waits a bounded time for room in the transmitter. */
	for (waited = 0; waited < PL011_TRANSMIT_WAIT_LIMIT; waited++) {
		/* Stops once the transmitter can take a byte. */
		flags = read_register(port, PL011_FLAGS);
		if ((flags & PL011_FLAGS_TX_FULL) == 0)
			break;
	}

	/* Sends the byte, unless the transmitter never had room. */
	if (waited < PL011_TRANSMIT_WAIT_LIMIT)
		write_register(port, PL011_DATA, byte);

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
drv_pl011_line_init(
	struct drv_pl011 *port,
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
 * Names the error the upper bits of a received data register word report.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/amba-pl011.c
 * (pl011_rx_chars looks at the break bit first, then parity, framing and
 * overrun).
 */
enum tty_line_error
drv_pl011_receive_error(
	uint32_t data)
{
	/* A break is reported before the parity and framing errors it also causes. */
	if ((data & PL011_DATA_BREAK) != 0)
		return TTY_LINE_ERROR_BREAK;

	/* Names a parity error. */
	if ((data & PL011_DATA_PARITY) != 0)
		return TTY_LINE_ERROR_PARITY;

	/* Names a framing error. */
	if ((data & PL011_DATA_FRAMING) != 0)
		return TTY_LINE_ERROR_FRAMING;

	/* Names an overrun. */
	if ((data & PL011_DATA_OVERRUN) != 0)
		return TTY_LINE_ERROR_OVERRUN;

	/* Succeeded: the character came in clean. */
	return TTY_LINE_ERROR_NONE;
}

/* Finds the first present node of a PL011. */
static int
find_uart(
	const struct drv_fdt *fdt,
	uint32_t *node)
{
	uint32_t candidate;
	bool present;
	int error;

	/* Walks the PL011 nodes until a present one is found. */
	candidate = DRV_FDT_NO_NODE;
	for (;;) {
		/* Finds the next node; none left means the tree has no usable UART. */
		error = drv_fdt_find_compatible(fdt, "arm,pl011", candidate, &candidate);
		if (error != 0)
			return error;

		/* Skips a node the tree marks as not present. */
		present = drv_fdt_node_enabled(fdt, candidate);
		if (present)
			break;
	}

	/* Succeeded: the first present PL011. */
	*node = candidate;
	return 0;
}

/* Reads the GIC interrupt number of a node's first interrupt specifier. */
static int
read_interrupt(
	const struct drv_fdt *fdt,
	uint32_t node,
	int *irq)
{
	const uint8_t *value;
	uint32_t length;
	uint32_t type;
	uint32_t number;
	int error;

	/* A UART without an interrupt cannot be read by interrupt. */
	error = drv_fdt_property(fdt, node, "interrupts", &value, &length);
	if (error != 0)
		return error;

	/* Refuses a specifier that is not the GIC's three cells. */
	if (length < PL011_GIC_CELLS * 4U)
		return EINVAL;

	/* The specifier's type and its number within that type. */
	type = (uint32_t)drv_fdt_cells_value(value, 0, 1);
	number = (uint32_t)drv_fdt_cells_value(value, 1, 1);

	/* Numbers the interrupt as the GIC does. */
	if (type == PL011_GIC_TYPE_SHARED) {
		*irq = (int)(number + PL011_GIC_FIRST_SHARED);
	} else if (type == PL011_GIC_TYPE_PRIVATE) {
		*irq = (int)(number + PL011_GIC_FIRST_PRIVATE);
	} else {
		return EINVAL;
	}

	/* Succeeded: the interrupt's GIC number. */
	return 0;
}

/* Reads one 32-bit register. */
static uint32_t
read_register(
	const struct drv_pl011 *port,
	uint32_t offset)
{
	uint32_t value;

	/* Every PL011 register is read as a word. */
	value = kern_mmio_read32((const volatile void *)(port->base + offset));

	/* Succeeded: the register's value. */
	return value;
}

/* Writes one 32-bit register. */
static void
write_register(
	const struct drv_pl011 *port,
	uint32_t offset,
	uint32_t value)
{
	/* Every PL011 register is written as a word. */
	kern_mmio_write32((volatile void *)(port->base + offset), value);
}

/*
 * Takes what the receiver holds, at most one interrupt's worth, and hands
 * each byte, with the error the line reported for it, to the receiver when
 * deliver is set.
 *
 * The registers are read with the output lock held, because another
 * processor changing the line disables the UART.  The bytes are kept aside
 * and handed on after the lock is let go, because the receiver may echo
 * and an echo takes the lock again.
 */
static void
drain_receiver(
	struct drv_pl011 *port,
	bool deliver)
{
	uint8_t bytes[PL011_DRAIN_LIMIT];
	enum tty_line_error errors[PL011_DRAIN_LIMIT];
	bool interrupts_enabled;
	unsigned drained;
	unsigned count;
	uint32_t flags;
	uint32_t data;
	bool owned;

	/* Keeps the receiver's registers to this processor while they are read. */
	owned = lock_output(port, &interrupts_enabled);

	/* Takes each byte the receiver holds. */
	count = 0;
	for (drained = 0; drained < PL011_DRAIN_LIMIT; drained++) {
		/* Stops once the receiver holds nothing. */
		flags = read_register(port, PL011_FLAGS);
		if ((flags & PL011_FLAGS_RX_EMPTY) != 0)
			break;

		/* Takes the byte, which also frees its place in the receiver, and what the line said of it. */
		data = read_register(port, PL011_DATA);
		bytes[count] = (uint8_t)(data & PL011_DATA_CHARACTER);
		errors[count] = drv_pl011_receive_error(data);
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
 * Serves the UART's interrupt: clears the receive interrupts, hands the
 * received bytes on and ends the interrupt.
 */
static void
uart_interrupt(
	int irq,
	kern_irq_ack_t acknowledge,
	void *argument)
{
	struct drv_pl011 *port;

	UNUSED_PARAMETER(irq);

	/* Finds the port the handler was installed for. */
	port = (struct drv_pl011 *)argument;

	/* Clears what is served now; a byte that arrives after the drain raises the interrupt again. */
	write_register(port, PL011_INTERRUPT_CLEAR, PL011_INTERRUPT_ALL);

	/* Hands what arrived to the receiver. */
	drain_receiver(port, port->input_started);

	/* Ends the interrupt at its controller. */
	kern_irq_send_eoi(acknowledge);
}
/*
 * Reads the clock the first entry of the node's clocks property names:
 * that clock's node must carry a clock-frequency.  Returns 0 when the
 * tree does not say.
 */
static uint32_t
read_clock_frequency(
	const struct drv_fdt *fdt,
	uint32_t node)
{
	const uint8_t *value;
	uint32_t length;
	uint32_t phandle;
	uint32_t clock_node;
	int error;

	/* Reads the clocks the UART names; the first is the one its divisor divides. */
	error = drv_fdt_property(fdt, node, "clocks", &value, &length);
	if (error != 0 || length < 4U)
		return 0U;

	/* Finds the node of that clock. */
	phandle = (uint32_t)drv_fdt_cells_value(value, 0, 1);
	error = drv_fdt_find_phandle(fdt, phandle, &clock_node);
	if (error != 0)
		return 0U;

	/* Reads the frequency a fixed clock states. */
	error = drv_fdt_property(fdt, clock_node, "clock-frequency", &value, &length);
	if (error != 0 || length < 4U)
		return 0U;

	/* Succeeded: the clock's frequency. */
	return (uint32_t)drv_fdt_cells_value(value, 0, 1);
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
	struct drv_pl011 *port,
	bool *interrupts_enabled)
{
	unsigned previous;
	unsigned spins;
	bool owned;

	/* Keeps an interrupt from coming into the section. */
	*interrupts_enabled = kern_irq_disable();

	/* Waits a bounded time for the line. */
	owned = false;
	for (spins = 0; spins < PL011_LOCK_SPIN_LIMIT; spins++) {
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
	struct drv_pl011 *port,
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
 * Waits a bounded time, by the clock and with interrupts off, until the
 * flags satisfy a wait: the bits of want set and the bits of clear clear.
 * Reports whether they did in time.
 */
static bool
wait_flags(
	struct drv_pl011 *port,
	uint32_t want,
	uint32_t clear,
	uint64_t ticks)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t flags;

	/* Works out when the wait ends: the clock runs with interrupts off. */
	now = clock_ticks();
	deadline = now + ticks;

	/* Looks at the flags until they say what is wanted or the time is up. */
	for (;;) {
		/* Stops once the wanted bits are set and the unwanted ones clear. */
		flags = read_register(port, PL011_FLAGS);
		if ((flags & want) == want && (flags & clear) == 0U)
			return true;

		/* Gives up when the time is up. */
		now = clock_ticks();
		if (now >= deadline)
			return false;
	}
}

/*
 * Reads the line's settings from its registers.  The caller holds the
 * line.
 */
static void
read_line(
	struct drv_pl011 *port,
	struct pl011_line_state *state)
{
	uint32_t integer;
	uint32_t fraction;
	uint32_t divisor;
	uint32_t line_control;
	uint64_t speed;
	uint32_t named;

	/* Reads the line control, control and divisor registers. */
	line_control = read_register(port, PL011_LINE_CONTROL);
	state->line_control = line_control;
	state->control = read_register(port, PL011_CONTROL);
	integer = read_register(port, PL011_INTEGER_DIVISOR);
	fraction = read_register(port, PL011_FRACTION_DIVISOR);

	/* The word length is the register's two bits above five. */
	state->settings.char_bits = 5U + ((line_control & PL011_LINE_WORD_MASK) >> PL011_LINE_WORD_SHIFT);

	/* One stop bit, or two. */
	if ((line_control & PL011_LINE_STOP_TWO) != 0) {
		state->settings.stop_bits = 2U;
	} else {
		state->settings.stop_bits = 1U;
	}

	/* The parity the register enables, and whether it is even. */
	if ((line_control & PL011_LINE_PARITY) == 0) {
		state->settings.parity = TTY_LINE_PARITY_NONE;
	} else if ((line_control & PL011_LINE_PARITY_EVEN) != 0) {
		state->settings.parity = TTY_LINE_PARITY_EVEN;
	} else {
		state->settings.parity = TTY_LINE_PARITY_ODD;
	}

	/* Names the speed the divisor gives, when the clock and the divisor allow it. */
	divisor = (integer << PL011_FRACTION_BITS) | (fraction & PL011_FRACTION_MASK);
	named = 0U;
	if (port->clock_hz != 0U && divisor != 0U) {
		speed = drv_uart_pl011_baud(port->clock_hz, divisor);
		named = drv_uart_named_baud(speed);
	}

	/* Reports the speed when it is known, and the board's idea of it otherwise. */
	if (named != 0U) {
		state->baud_known = true;
		state->settings.baud = named;
	} else {
		state->baud_known = false;
		state->settings.baud = fallback_speed(port);
	}
}

/* Reports the speed a board that does not know the line's gives, never zero. */
static uint32_t
fallback_speed(
	const struct drv_pl011 *port)
{
	/* A board that gave none gets the default. */
	if (port->fallback_baud == 0U)
		return DRV_UART_BAUD_DEFAULT;

	/* Succeeded: the board's idea of the speed. */
	return port->fallback_baud;
}

/*
 * Works out the line control register a change asks for: the items the
 * wanted settings name are taken from them, and everything else, the
 * break and stick parity bits and the FIFO enable included, stays as it
 * is.  The items it took are put in attempted.
 */
static uint32_t
build_line_control(
	const struct pl011_line_state *before,
	const struct tty_line_settings *wanted,
	unsigned items,
	unsigned *attempted)
{
	uint32_t line_control;

	/* Starts from the bits that are not an item. */
	line_control = before->line_control & (PL011_LINE_BREAK | PL011_LINE_STICK | PL011_LINE_FIFO);
	*attempted = 0U;

	/* The word length: the five to eight bits the register holds. */
	if ((items & TTY_LINE_ITEM_CHAR_BITS) != 0 && wanted->char_bits >= 5U && wanted->char_bits <= 8U) {
		line_control |= (wanted->char_bits - 5U) << PL011_LINE_WORD_SHIFT;
		*attempted |= TTY_LINE_ITEM_CHAR_BITS;
	} else {
		line_control |= before->line_control & PL011_LINE_WORD_MASK;
	}

	/* The stop bits: one, or two. */
	if ((items & TTY_LINE_ITEM_STOP_BITS) != 0 && (wanted->stop_bits == 1U || wanted->stop_bits == 2U)) {
		if (wanted->stop_bits == 2U)
			line_control |= PL011_LINE_STOP_TWO;

		/* Records that the stop bits were taken. */
		*attempted |= TTY_LINE_ITEM_STOP_BITS;
	} else {
		line_control |= before->line_control & PL011_LINE_STOP_TWO;
	}

	/* The parity: none, even or odd. */
	if ((items & TTY_LINE_ITEM_PARITY) != 0) {
		if (wanted->parity == TTY_LINE_PARITY_EVEN) {
			line_control |= PL011_LINE_PARITY | PL011_LINE_PARITY_EVEN;
		} else if (wanted->parity == TTY_LINE_PARITY_ODD) {
			line_control |= PL011_LINE_PARITY;
		}

		/* Records that the parity was taken. */
		*attempted |= TTY_LINE_ITEM_PARITY;
	} else {
		line_control |= before->line_control & (PL011_LINE_PARITY | PL011_LINE_PARITY_EVEN);
	}

	/* Succeeded: the register's new value. */
	return line_control;
}

/*
 * Raises or drops the line's break, a bit of the line control register,
 * with the line held.
 */
static void
set_break(
	struct drv_pl011 *port,
	bool on)
{
	bool interrupts_enabled;
	uint32_t line_control;
	bool owned;

	/* Keeps the line to this processor while the register is changed. */
	owned = lock_output(port, &interrupts_enabled);

	/* Sets or clears the break bit and nothing else. */
	line_control = read_register(port, PL011_LINE_CONTROL);
	if (on) {
		line_control |= PL011_LINE_BREAK;
	} else {
		line_control &= ~PL011_LINE_BREAK;
	}

	/* Writes the register back. */
	write_register(port, PL011_LINE_CONTROL, line_control);

	/* Lets the other processors at the line. */
	unlock_output(port, owned, interrupts_enabled);
}

/*
 * Reads the console line's settings from the hardware.
 */
static void
line_get(
	void *line,
	struct tty_line_settings *actual)
{
	struct drv_pl011 *port;
	struct pl011_line_state state;
	bool interrupts_enabled;
	bool owned;

	/* Finds the port the line is. */
	port = (struct drv_pl011 *)line;

	/* Keeps the line to this processor while its registers are read. */
	owned = lock_output(port, &interrupts_enabled);

	/* Reads the settings. */
	read_line(port, &state);

	/* Lets the other processors at the line. */
	unlock_output(port, owned, interrupts_enabled);

	/* Reports the settings. */
	*actual = state.settings;
}

/*
 * Changes the line's items, once the transmitter has sent what it holds.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/amba-pl011.c
 * (pl011_set_termios writes the integer divisor, then the fraction, and
 * the line control register after both, which latches them) and FreeBSD
 * 15.0 sys/dev/uart/uart_dev_pl011.c (the UART is disabled while the
 * line is changed).
 */
static unsigned
line_set(
	void *line,
	const struct tty_line_settings *wanted,
	unsigned items,
	struct tty_line_settings *actual)
{
	struct drv_pl011 *port;
	struct pl011_line_state before;
	struct pl011_line_state after;
	bool interrupts_enabled;
	uint32_t line_control;
	uint32_t divisor;
	unsigned attempted;
	unsigned changed;
	bool change_baud;
	bool emptied;
	bool owned;

	/* Finds the port the line is. */
	port = (struct drv_pl011 *)line;

	/* Lets the transmitter send what the terminal wrote, sleeping while it does; a timeout is caught below. */
	(void)line_drain(port);

	/* Keeps the line to this processor while it is changed. */
	owned = lock_output(port, &interrupts_enabled);

	/* Changes nothing when the line could not be had. */
	if (!owned) {
		read_line(port, &after);
		unlock_output(port, owned, interrupts_enabled);
		*actual = after.settings;
		return 0U;
	}

	/* Changes nothing when the transmitter does not empty in time. */
	emptied = wait_flags(port, PL011_FLAGS_TX_EMPTY, PL011_FLAGS_BUSY, kern_ms_to_ticks(PL011_EMPTY_WAIT_MILLISECONDS));
	if (!emptied) {
		read_line(port, &after);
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
		divisor = drv_uart_pl011_divisor(port->clock_hz, wanted->baud);
		if (divisor != 0U) {
			change_baud = true;
			attempted |= TTY_LINE_ITEM_BAUD;
		}
	}

	/* Disables the UART and waits for it to stop being busy; a UART that does not stop is written anyway. */
	write_register(port, PL011_CONTROL, before.control & ~PL011_CONTROL_ENABLE);
	(void)wait_flags(port, 0U, PL011_FLAGS_BUSY, kern_us_to_ticks(PL011_BUSY_WAIT_MICROSECONDS));

	/* Turns the FIFOs off, which discards what the transmitter holds. */
	write_register(port, PL011_LINE_CONTROL, before.line_control & ~PL011_LINE_FIFO);

	/* Writes the divisor, integer part then fraction, when the speed changes. */
	if (change_baud) {
		write_register(port, PL011_INTEGER_DIVISOR, divisor >> PL011_FRACTION_BITS);
		write_register(port, PL011_FRACTION_DIVISOR, divisor & PL011_FRACTION_MASK);
	}

	/* Writes the line control register after the divisor, which latches both. */
	write_register(port, PL011_LINE_CONTROL, line_control);

	/* Puts the control register back, enabling the UART again. */
	write_register(port, PL011_CONTROL, before.control);

	/* Reads what the line is now, whatever the writes did. */
	read_line(port, &after);

	/* Lets the other processors at the line. */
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

/* Raises or drops DTR and RTS, leaving the other control bits as they are. */
static void
line_modem(
	void *line,
	int assert)
{
	struct drv_pl011 *port;
	bool interrupts_enabled;
	uint32_t control;
	bool owned;

	/* Finds the port the line is. */
	port = (struct drv_pl011 *)line;

	/* Keeps the line to this processor while the register is changed. */
	owned = lock_output(port, &interrupts_enabled);

	/* Raises or drops the two lines. */
	control = read_register(port, PL011_CONTROL);
	if (assert != 0) {
		control |= PL011_CONTROL_DTR | PL011_CONTROL_RTS;
	} else {
		control &= ~(PL011_CONTROL_DTR | PL011_CONTROL_RTS);
	}

	/* Writes the control register back. */
	write_register(port, PL011_CONTROL, control);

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
	struct drv_pl011 *port;

	/* Finds the port the line is. */
	port = (struct drv_pl011 *)line;

	/* Starts the break. */
	set_break(port, true);

	/* Lets the break last, with the line and interrupts free. */
	kern_usleep_range(milliseconds * 1000U, milliseconds * 1000U + PL011_BREAK_SLACK_MICROSECONDS);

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
	struct drv_pl011 *port;
	struct pl011_line_state state;
	uint64_t deadline;
	uint64_t now;
	unsigned milliseconds;
	uint32_t flags;
	bool emptied;

	/* Finds the port the line is. */
	port = (struct drv_pl011 *)line;

	/* Works out how long a full FIFO takes at the speed the line has. */
	read_line(port, &state);
	milliseconds = drv_uart_drain_milliseconds(state.settings.baud, PL011_FIFO_DEPTH);
	now = clock_ticks();
	deadline = now + kern_ms_to_ticks(milliseconds);

	/* Looks at the transmitter, sleeping a tick between looks, until it is empty or the time is up. */
	emptied = false;
	for (;;) {
		/* Stops once the FIFO is empty and the shift register has sent its character. */
		flags = read_register(port, PL011_FLAGS);
		if ((flags & PL011_FLAGS_TX_EMPTY) != 0 && (flags & PL011_FLAGS_BUSY) == 0) {
			emptied = true;
			break;
		}

		/* Gives up when the time is up. */
		now = clock_ticks();
		if (now >= deadline)
			break;

		/* Lets other work run until the next look. */
		kern_thread_sleep_until(now + PL011_DRAIN_SLEEP_TICKS);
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
	struct drv_pl011 *port;

	/* Finds the port the line is. */
	port = (struct drv_pl011 *)line;

	/* Sends it the way the console's characters go: never sleeping. */
	drv_pl011_putc_polled(port, byte);
}
