/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The receiving side and the polled sending side of a Cadence UART, the
 * Zynq-7000's.
 *
 * The board names the UART's address and GIC interrupt, and, through
 * drv_cdns_uart_line_init(), the rate the divisors divide.  The line's
 * speed, framing and enables are the hardware layer's until the UART is
 * registered as the console's line; from then on the terminal may change
 * the speed, the framing and the modem lines, and the driver writes the
 * mode, divisor and control registers for it.  It writes the receive
 * trigger level, the receive timeout, the interrupt registers and, to send
 * a byte, the FIFO.
 *
 * Reading is by interrupt: the receive trigger (a byte in the FIFO, with
 * the trigger level at one) and the receive timeout both raise it.  The
 * handler clears the status it is about to serve, then drains what the
 * receiver holds, a bounded number of bytes per interrupt, and hands each
 * byte to the receiver function its starter gave.  A byte that arrives
 * after the drain raises the interrupt again.
 *
 * Sending is by polling, so that the console may write from an interrupt
 * and on a fatal stop; one byte is sent at a time under a lock the sender
 * takes for a bounded time.
 *
 * Values referenced: Linux v6.12 drivers/tty/serial/xilinx_uartps.c, the
 * register offsets CDNS_UART_IER 0x08, IDR 0x0c, ISR 0x14, RXTOUT 0x1c,
 * RXWM 0x20, SR 0x2c and FIFO 0x30, the interrupt bits
 * CDNS_UART_IXR_RXTRIG (bit 0) and CDNS_UART_IXR_TOUT (bit 8), the status
 * bits CDNS_UART_SR_RXEMPTY (bit 1) and CDNS_UART_SR_TXFULL (bit 4), the
 * default receive timeout of 10 and
 * the write of the read status back to the ISR to clear it.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/serial/cdns-uart.h>

#include <drivers/serial/uart-line.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/irq.h>
#include <drivers/kapi/pmem.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/tty.h>
#include <uapi/errno.h>

/* The registers the driver uses, by their offsets. */
#define CDNS_UART_INTERRUPT_ENABLE	0x08U
#define CDNS_UART_INTERRUPT_DISABLE	0x0cU
#define CDNS_UART_INTERRUPT_STATUS	0x14U
#define CDNS_UART_RX_TIMEOUT		0x1cU
#define CDNS_UART_RX_TRIGGER_LEVEL	0x20U
#define CDNS_UART_STATUS		0x2cU
#define CDNS_UART_FIFO			0x30U

/* How many bytes of address space the registers take. */
#define CDNS_UART_WINDOW		0x1000U

/* The receive trigger and receive timeout interrupts, and every interrupt the UART has. */
#define CDNS_UART_INTERRUPT_RX_TRIGGER	0x0001U
#define CDNS_UART_INTERRUPT_RX_TIMEOUT	0x0100U
#define CDNS_UART_INTERRUPT_ALL		0x3fffU

/* The status register's bits that say the receiver holds nothing and the transmitter is full. */
#define CDNS_UART_STATUS_RX_EMPTY	0x002U
#define CDNS_UART_STATUS_TX_FULL	0x010U

/*
 * How many times a sender reads the status for room in the transmitter
 * before it drops the byte, and how many times it tries for the line
 * before it sends without it (a holder that stopped on a fatal error never
 * lets go).
 */
#define CDNS_UART_TRANSMIT_WAIT_LIMIT	100000U
#define CDNS_UART_LOCK_SPIN_LIMIT	1000000U

/*
 * The receive trigger level, one byte, so each byte is taken as it
 * arrives; and the receive timeout, in units of four bit times, which
 * catches a byte left below a higher level.
 */
#define CDNS_UART_TRIGGER_ONE_BYTE	1U
#define CDNS_UART_TIMEOUT_DEFAULT	10U

/* The received character in the FIFO register. */
#define CDNS_UART_FIFO_CHARACTER	0x0ffU

/*
 * How many bytes one interrupt takes.  A line that never stops delivering
 * must not keep the processor in the handler for ever; what is left raises
 * the interrupt again.
 */
#define CDNS_UART_DRAIN_LIMIT		64U

/* Marks a parameter the interrupt handler's signature carries but the driver does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * The registers the line operations use besides those above, and the bits
 * of them: the control register that resets, enables and disables the
 * transmitter and receiver and holds the break; the mode register that
 * holds the character length, parity and stop bits; the baud rate
 * generator and divider; the modem control register; the status bits that
 * say the transmitter is empty and active; and the interrupt status bits
 * that report a received error.
 *
 * Values referenced: Linux 7.2 drivers/tty/serial/xilinx_uartps.c (CR 0x00
 * with RXRST 0x01, TXRST 0x02, RX_EN 0x04, RX_DIS 0x08, TX_EN 0x10, TX_DIS
 * 0x20, STARTBRK 0x80, STOPBRK 0x100; MR 0x04 with CLKS bit 0, CHRL bits
 * 2:1 where 0 is eight, 4 is seven and 6 is six bits, PAR bits 5:3 where
 * 0 is even, 0x08 odd and 0x20 none, NBSTOP bits 7:6 where 0x80 is two;
 * BAUDGEN 0x18; MODEMCR 0x24 with DTR 0x01 and RTS 0x02; BAUDDIV 0x34;
 * SR TXEMPTY 0x08 and TACTIVE 0x800; ISR PARITY 0x80, FRAMING 0x40 and
 * OVERRUN 0x20).
 */
#define CDNS_UART_CONTROL		0x00U
#define CDNS_UART_MODE			0x04U
#define CDNS_UART_BAUD_GENERATOR	0x18U
#define CDNS_UART_MODEM_CONTROL		0x24U
#define CDNS_UART_BAUD_DIVIDER		0x34U
#define CDNS_UART_CONTROL_RX_RESET	0x001U
#define CDNS_UART_CONTROL_TX_RESET	0x002U
#define CDNS_UART_CONTROL_RX_ENABLE	0x004U
#define CDNS_UART_CONTROL_RX_DISABLE	0x008U
#define CDNS_UART_CONTROL_TX_ENABLE	0x010U
#define CDNS_UART_CONTROL_TX_DISABLE	0x020U
#define CDNS_UART_CONTROL_START_BREAK	0x080U
#define CDNS_UART_CONTROL_STOP_BREAK	0x100U
#define CDNS_UART_MODE_CLOCK_DIVIDED	0x001U
#define CDNS_UART_MODE_CHARACTER_MASK	0x006U
#define CDNS_UART_MODE_CHARACTER_8	0x000U
#define CDNS_UART_MODE_CHARACTER_7	0x004U
#define CDNS_UART_MODE_CHARACTER_6	0x006U
#define CDNS_UART_MODE_PARITY_MASK	0x038U
#define CDNS_UART_MODE_PARITY_EVEN	0x000U
#define CDNS_UART_MODE_PARITY_ODD	0x008U
#define CDNS_UART_MODE_PARITY_NONE	0x020U
#define CDNS_UART_MODE_STOP_MASK	0x0c0U
#define CDNS_UART_MODE_STOP_TWO		0x080U
#define CDNS_UART_MODEM_DTR		0x01U
#define CDNS_UART_MODEM_RTS		0x02U
#define CDNS_UART_STATUS_TX_EMPTY	0x008U
#define CDNS_UART_STATUS_TX_ACTIVE	0x800U
#define CDNS_UART_INTERRUPT_PARITY	0x080U
#define CDNS_UART_INTERRUPT_FRAMING	0x040U
#define CDNS_UART_INTERRUPT_OVERRUN	0x020U

/*
 * How much a mode register's clock select divides the clock by when it is
 * set.
 *
 * Values referenced: Linux 7.2 drivers/tty/serial/xilinx_uartps.c (the
 * reference clock divided by 8 when CLKS is set).
 */
#define CDNS_UART_CLOCK_PRESCALE	8U

/*
 * How long the line operations wait with interrupts off for the
 * transmitter to empty and for the resets to finish, and how deep a FIFO a
 * drain has to wait out.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/xilinx_uartps.c
 * (cdns_uart_set_termios disables the transmitter and receiver, writes
 * the divisors, resets both and waits for the reset bits to clear before
 * enabling them).
 */
#define CDNS_UART_EMPTY_WAIT_MILLISECONDS	5U
#define CDNS_UART_RESET_WAIT_MICROSECONDS	1000U
#define CDNS_UART_FIFO_DEPTH			64U

/* How long a drain sleeps between two looks at the transmitter, in ticks. */
#define CDNS_UART_DRAIN_SLEEP_TICKS		1U

/* How much longer than asked a break may last: the sleep's slack, in microseconds. */
#define CDNS_UART_BREAK_SLACK_MICROSECONDS	10000U

/*
 * What one look at the line's registers found: the settings as the
 * terminal sees them, the mode register that holds them, and whether the
 * speed could be worked out from the divisors.
 */
struct cdns_line_state {
	struct tty_line_settings settings;
	uint32_t mode;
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
const struct tty_line_ops drv_cdns_uart_line_ops = {
	.get = line_get,
	.set = line_set,
	.modem = line_modem,
	.send_break = line_send_break,
	.drain = line_drain,
	.send_control = line_send_control
};

static uint32_t read_register(const struct drv_cdns_uart *port, uint32_t offset);
static void write_register(const struct drv_cdns_uart *port, uint32_t offset, uint32_t value);
static void drain_receiver(struct drv_cdns_uart *port, bool deliver, enum tty_line_error first_error);
static void uart_interrupt(int irq, kern_irq_ack_t acknowledge, void *argument);
static bool lock_output(struct drv_cdns_uart *port, bool *interrupts_enabled);
static void unlock_output(struct drv_cdns_uart *port, bool owned, bool interrupts_enabled);
static bool wait_transmitter_empty(struct drv_cdns_uart *port, uint64_t ticks);
static bool wait_resets_done(struct drv_cdns_uart *port, uint64_t ticks);
static void read_line(struct drv_cdns_uart *port, struct cdns_line_state *state);
static uint32_t fallback_speed(const struct drv_cdns_uart *port);
static uint32_t build_mode(const struct cdns_line_state *before, const struct tty_line_settings *wanted, unsigned items, unsigned *attempted);
static void set_break(struct drv_cdns_uart *port, bool on);

/*
 * Maps a Cadence UART's registers and turns its interrupts off.
 */
int
drv_cdns_uart_attach(
	struct drv_cdns_uart *port,
	uint64_t physical,
	int irq)
{
	void *mapped;
	int error;

	/* Refuses a missing port and an interrupt the GIC cannot have. */
	if (port == NULL || irq <= 0)
		return EINVAL;

	/* Maps the registers, uncached as every device register is. */
	error = kern_device_map(physical, CDNS_UART_WINDOW, KERN_DEVICE_UNCACHED, &mapped);
	if (error != 0)
		return error;

	/* Fills the port; input is started separately. */
	port->physical = physical;
	port->base = (uintptr_t)mapped;
	port->irq = irq;
	port->receive = NULL;
	port->input_started = false;
	port->output_lock = 0;
	port->clock_hz = 0U;
	port->fallback_baud = 0U;

	/* No interrupt until the input starts: the console's output is polled. */
	write_register(port, CDNS_UART_INTERRUPT_DISABLE, CDNS_UART_INTERRUPT_ALL);

	/* Succeeded: the UART's registers are reachable. */
	return 0;
}

/*
 * Starts taking received bytes by interrupt.
 */
int
drv_cdns_uart_start_input(
	struct drv_cdns_uart *port,
	drv_cdns_uart_receive_t receive)
{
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

	/* Raises the receive interrupt at each byte, and at a byte that waits too long. */
	write_register(port, CDNS_UART_RX_TRIGGER_LEVEL, CDNS_UART_TRIGGER_ONE_BYTE);
	write_register(port, CDNS_UART_RX_TIMEOUT, CDNS_UART_TIMEOUT_DEFAULT);

	/*
	 * Drops what the line carried before anything could read it, and
	 * every status it left raised: the first byte the reader sees must be
	 * the first one typed to it.
	 */
	drain_receiver(port, false, TTY_LINE_ERROR_NONE);
	write_register(port, CDNS_UART_INTERRUPT_STATUS, CDNS_UART_INTERRUPT_ALL);

	/*
	 * Publishes the receiver before the interrupt can run: the handler
	 * delivers only once input_started is set.
	 */
	port->receive = receive;
	port->input_started = true;

	/* Has the UART raise its interrupt for a received byte, a byte left waiting, and a received error. */
	write_register(port, CDNS_UART_INTERRUPT_ENABLE,
		       CDNS_UART_INTERRUPT_RX_TRIGGER | CDNS_UART_INTERRUPT_RX_TIMEOUT |
		       CDNS_UART_INTERRUPT_PARITY | CDNS_UART_INTERRUPT_FRAMING |
		       CDNS_UART_INTERRUPT_OVERRUN);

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
drv_cdns_uart_putc_polled(
	struct drv_cdns_uart *port,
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
	for (spins = 0; spins < CDNS_UART_LOCK_SPIN_LIMIT; spins++) {
		/* Stops once this processor holds the line. */
		previous = __atomic_exchange_n(&port->output_lock, 1U, __ATOMIC_ACQUIRE);
		if (previous == 0U) {
			owned = true;
			break;
		}
	}

	/* Waits a bounded time for room in the transmitter. */
	for (waited = 0; waited < CDNS_UART_TRANSMIT_WAIT_LIMIT; waited++) {
		/* Stops once the transmitter can take a byte. */
		status = read_register(port, CDNS_UART_STATUS);
		if ((status & CDNS_UART_STATUS_TX_FULL) == 0)
			break;
	}

	/* Sends the byte, unless the transmitter never had room. */
	if (waited < CDNS_UART_TRANSMIT_WAIT_LIMIT)
		write_register(port, CDNS_UART_FIFO, byte);

	/* Lets the other processors send. */
	if (owned)
		__atomic_store_n(&port->output_lock, 0U, __ATOMIC_RELEASE);

	/* Restores interrupts only when they were on. */
	if (interrupts_enabled)
		kern_irq_enable();
}

/*
 * Gives a port the clock its divisors divide and the speed to report while
 * the speed cannot be read.
 */
void
drv_cdns_uart_line_init(
	struct drv_cdns_uart *port,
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

/* Reads one 32-bit register. */
static uint32_t
read_register(
	const struct drv_cdns_uart *port,
	uint32_t offset)
{
	uint32_t value;

	/* Every register of the UART is read as a word. */
	value = kern_mmio_read32((const volatile void *)(port->base + offset));

	/* Succeeded: the register's value. */
	return value;
}

/* Writes one 32-bit register. */
static void
write_register(
	const struct drv_cdns_uart *port,
	uint32_t offset,
	uint32_t value)
{
	/* Every register of the UART is written as a word. */
	kern_mmio_write32((volatile void *)(port->base + offset), value);
}

/*
 * Takes what the receiver holds, at most one interrupt's worth, and hands
 * each byte to the receiver when deliver is set.
 *
 * The UART reports a parity, framing or overrun error in its interrupt
 * status rather than with each character, so the error the interrupt
 * reported, first_error, is put on the first byte this call takes; a
 * framing error on a zero byte is a break.  The registers are read with
 * the output lock held, because another processor changing the line
 * disables the receiver.  The bytes are kept aside and handed on after the
 * lock is let go, because the receiver may echo and an echo takes the lock
 * again.
 *
 * Procedure referenced: Linux 7.2 drivers/tty/serial/xilinx_uartps.c
 * (cdns_uart_handle_rx reads the interrupt status's error bits once per
 * pass and applies them to the characters of the pass; a framing error on
 * a zero character is a break).
 */
static void
drain_receiver(
	struct drv_cdns_uart *port,
	bool deliver,
	enum tty_line_error first_error)
{
	uint8_t bytes[CDNS_UART_DRAIN_LIMIT];
	enum tty_line_error errors[CDNS_UART_DRAIN_LIMIT];
	bool interrupts_enabled;
	unsigned drained;
	unsigned count;
	uint32_t status;
	uint32_t data;
	bool owned;

	/* Keeps the receiver's registers to this processor while they are read. */
	owned = lock_output(port, &interrupts_enabled);

	/* Takes each byte the receiver holds. */
	count = 0;
	for (drained = 0; drained < CDNS_UART_DRAIN_LIMIT; drained++) {
		/* Stops once the receiver holds nothing. */
		status = read_register(port, CDNS_UART_STATUS);
		if ((status & CDNS_UART_STATUS_RX_EMPTY) != 0)
			break;

		/* Takes the byte, which also frees its place in the receiver. */
		data = read_register(port, CDNS_UART_FIFO);
		bytes[count] = (uint8_t)(data & CDNS_UART_FIFO_CHARACTER);
		errors[count] = TTY_LINE_ERROR_NONE;
		count++;
	}

	/* Lets the other processors at the registers. */
	unlock_output(port, owned, interrupts_enabled);

	/* Puts the interrupt's error on the first byte, a zero byte with a framing error being a break. */
	if (count != 0U) {
		errors[0] = first_error;
		if (first_error == TTY_LINE_ERROR_FRAMING && bytes[0] == 0U)
			errors[0] = TTY_LINE_ERROR_BREAK;
	}

	/* Hands the bytes on, unless they are ones from before the start. */
	if (!deliver)
		return;

	/* Hands each byte on. */
	for (drained = 0; drained < count; drained++)
		port->receive(bytes[drained], errors[drained]);
}

/*
 * Serves the UART's interrupt: clears the status it serves, hands the
 * received bytes on and ends the interrupt.
 */
static void
uart_interrupt(
	int irq,
	kern_irq_ack_t acknowledge,
	void *argument)
{
	struct drv_cdns_uart *port;
	enum tty_line_error error;
	uint32_t status;

	UNUSED_PARAMETER(irq);

	/* Finds the port the handler was installed for. */
	port = (struct drv_cdns_uart *)argument;

	/*
	 * Clears the raised status by writing it back; a byte that arrives
	 * after the drain raises the interrupt again.
	 */
	status = read_register(port, CDNS_UART_INTERRUPT_STATUS);
	write_register(port, CDNS_UART_INTERRUPT_STATUS, status);

	/* Names the error the status reported, if any: parity, then framing, then overrun. */
	error = TTY_LINE_ERROR_NONE;
	if ((status & CDNS_UART_INTERRUPT_PARITY) != 0) {
		error = TTY_LINE_ERROR_PARITY;
	} else if ((status & CDNS_UART_INTERRUPT_FRAMING) != 0) {
		error = TTY_LINE_ERROR_FRAMING;
	} else if ((status & CDNS_UART_INTERRUPT_OVERRUN) != 0) {
		error = TTY_LINE_ERROR_OVERRUN;
	}

	/* Hands what arrived to the receiver. */
	drain_receiver(port, port->input_started, error);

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
	struct drv_cdns_uart *port,
	bool *interrupts_enabled)
{
	unsigned previous;
	unsigned spins;
	bool owned;

	/* Keeps an interrupt from coming into the section. */
	*interrupts_enabled = kern_irq_disable();

	/* Waits a bounded time for the line. */
	owned = false;
	for (spins = 0; spins < CDNS_UART_LOCK_SPIN_LIMIT; spins++) {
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
	struct drv_cdns_uart *port,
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
 * transmitter to be empty and no longer active.  Reports whether it was.
 */
static bool
wait_transmitter_empty(
	struct drv_cdns_uart *port,
	uint64_t ticks)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t status;

	/* Works out when the wait ends: the clock runs with interrupts off. */
	now = clock_ticks();
	deadline = now + ticks;

	/* Looks at the status until the transmitter is empty and idle or the time is up. */
	for (;;) {
		/* Stops once the FIFO is empty and the shift register has sent its character. */
		status = read_register(port, CDNS_UART_STATUS);
		if ((status & CDNS_UART_STATUS_TX_EMPTY) != 0 &&
		    (status & CDNS_UART_STATUS_TX_ACTIVE) == 0)
			return true;

		/* Gives up when the time is up. */
		now = clock_ticks();
		if (now >= deadline)
			return false;
	}
}

/*
 * Waits a bounded time, by the clock and with interrupts off, for the
 * transmitter and receiver resets the control register started to finish.
 * Reports whether they did.
 */
static bool
wait_resets_done(
	struct drv_cdns_uart *port,
	uint64_t ticks)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t control;

	/* Works out when the wait ends: the clock runs with interrupts off. */
	now = clock_ticks();
	deadline = now + ticks;

	/* Looks at the control register until both reset bits have cleared or the time is up. */
	for (;;) {
		/* The reset bits clear themselves when the reset is done. */
		control = read_register(port, CDNS_UART_CONTROL);
		if ((control & (CDNS_UART_CONTROL_TX_RESET | CDNS_UART_CONTROL_RX_RESET)) == 0U)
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
	struct drv_cdns_uart *port,
	struct cdns_line_state *state)
{
	uint32_t generator;
	uint32_t divider;
	uint32_t clock_hz;
	uint64_t speed;
	uint32_t named;
	uint32_t mode;

	/* Reads the mode register and the two divisors. */
	mode = read_register(port, CDNS_UART_MODE);
	state->mode = mode;
	generator = read_register(port, CDNS_UART_BAUD_GENERATOR);
	divider = read_register(port, CDNS_UART_BAUD_DIVIDER);

	/* The character length: eight bits, seven or six; the register holds no five. */
	if ((mode & CDNS_UART_MODE_CHARACTER_MASK) == CDNS_UART_MODE_CHARACTER_6) {
		state->settings.char_bits = 6U;
	} else if ((mode & CDNS_UART_MODE_CHARACTER_MASK) == CDNS_UART_MODE_CHARACTER_7) {
		state->settings.char_bits = 7U;
	} else {
		state->settings.char_bits = 8U;
	}

	/* One stop bit, or two. */
	if ((mode & CDNS_UART_MODE_STOP_MASK) == CDNS_UART_MODE_STOP_TWO) {
		state->settings.stop_bits = 2U;
	} else {
		state->settings.stop_bits = 1U;
	}

	/* The parity: even, odd, or none for every other value. */
	if ((mode & CDNS_UART_MODE_PARITY_MASK) == CDNS_UART_MODE_PARITY_EVEN) {
		state->settings.parity = TTY_LINE_PARITY_EVEN;
	} else if ((mode & CDNS_UART_MODE_PARITY_MASK) == CDNS_UART_MODE_PARITY_ODD) {
		state->settings.parity = TTY_LINE_PARITY_ODD;
	} else {
		state->settings.parity = TTY_LINE_PARITY_NONE;
	}

	/* The mode register may divide the clock before the divisors do. */
	clock_hz = port->clock_hz;
	if ((mode & CDNS_UART_MODE_CLOCK_DIVIDED) != 0)
		clock_hz /= CDNS_UART_CLOCK_PRESCALE;

	/* Names the speed the divisors give, when the clock and the divisors allow it. */
	named = 0U;
	if (clock_hz != 0U && generator != 0U) {
		speed = drv_uart_cdns_baud(clock_hz, generator, divider);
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
	const struct drv_cdns_uart *port)
{
	/* A board that gave none gets the default. */
	if (port->fallback_baud == 0U)
		return DRV_UART_BAUD_DEFAULT;

	/* Succeeded: the board's idea of the speed. */
	return port->fallback_baud;
}

/*
 * Works out the mode register a change asks for: the items the wanted
 * settings name and the register can hold are taken from them, and every
 * other bit stays as it is.  The items it took are put in attempted.  The
 * character length is left alone for a request of five bits, which the
 * register cannot hold.
 */
static uint32_t
build_mode(
	const struct cdns_line_state *before,
	const struct tty_line_settings *wanted,
	unsigned items,
	unsigned *attempted)
{
	uint32_t mode;

	/* Starts from the bits that are not an item. */
	mode = before->mode & ~(CDNS_UART_MODE_CHARACTER_MASK | CDNS_UART_MODE_PARITY_MASK | CDNS_UART_MODE_STOP_MASK);
	*attempted = 0U;

	/* The character length: six, seven or eight bits. */
	if ((items & TTY_LINE_ITEM_CHAR_BITS) != 0 && wanted->char_bits >= 6U && wanted->char_bits <= 8U) {
		if (wanted->char_bits == 6U) {
			mode |= CDNS_UART_MODE_CHARACTER_6;
		} else if (wanted->char_bits == 7U) {
			mode |= CDNS_UART_MODE_CHARACTER_7;
		} else {
			mode |= CDNS_UART_MODE_CHARACTER_8;
		}

		/* Records that the character length was taken. */
		*attempted |= TTY_LINE_ITEM_CHAR_BITS;
	} else {
		mode |= before->mode & CDNS_UART_MODE_CHARACTER_MASK;
	}

	/* The stop bits: one, or two. */
	if ((items & TTY_LINE_ITEM_STOP_BITS) != 0 && (wanted->stop_bits == 1U || wanted->stop_bits == 2U)) {
		if (wanted->stop_bits == 2U)
			mode |= CDNS_UART_MODE_STOP_TWO;

		/* Records that the stop bits were taken. */
		*attempted |= TTY_LINE_ITEM_STOP_BITS;
	} else {
		mode |= before->mode & CDNS_UART_MODE_STOP_MASK;
	}

	/* The parity: none, even or odd. */
	if ((items & TTY_LINE_ITEM_PARITY) != 0) {
		if (wanted->parity == TTY_LINE_PARITY_EVEN) {
			mode |= CDNS_UART_MODE_PARITY_EVEN;
		} else if (wanted->parity == TTY_LINE_PARITY_ODD) {
			mode |= CDNS_UART_MODE_PARITY_ODD;
		} else {
			mode |= CDNS_UART_MODE_PARITY_NONE;
		}

		/* Records that the parity was taken. */
		*attempted |= TTY_LINE_ITEM_PARITY;
	} else {
		mode |= before->mode & CDNS_UART_MODE_PARITY_MASK;
	}

	/* Succeeded: the register's new value. */
	return mode;
}

/*
 * Starts or stops the line's break, with the line held.  Starting it
 * clears the stop bit, and stopping it clears the start bit, so that only
 * one is ever asked for.
 */
static void
set_break(
	struct drv_cdns_uart *port,
	bool on)
{
	bool interrupts_enabled;
	uint32_t control;
	bool owned;

	/* Keeps the line to this processor while the register is changed. */
	owned = lock_output(port, &interrupts_enabled);

	/* Starts or stops the break and nothing else. */
	control = read_register(port, CDNS_UART_CONTROL);
	if (on) {
		control &= ~CDNS_UART_CONTROL_STOP_BREAK;
		control |= CDNS_UART_CONTROL_START_BREAK;
	} else {
		control &= ~CDNS_UART_CONTROL_START_BREAK;
		control |= CDNS_UART_CONTROL_STOP_BREAK;
	}

	/* Writes the control register back. */
	write_register(port, CDNS_UART_CONTROL, control);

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
	struct drv_cdns_uart *port;
	struct cdns_line_state state;
	bool interrupts_enabled;
	bool owned;

	/* Finds the port the line is. */
	port = (struct drv_cdns_uart *)line;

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
 * Procedure referenced: Linux 7.2 drivers/tty/serial/xilinx_uartps.c
 * (cdns_uart_set_termios disables the transmitter and receiver, writes
 * the mode register and the divisors, resets both and enables them, and
 * sets the receive timeout).
 */
static unsigned
line_set(
	void *line,
	const struct tty_line_settings *wanted,
	unsigned items,
	struct tty_line_settings *actual)
{
	struct drv_cdns_uart *port;
	struct cdns_line_state before;
	struct cdns_line_state after;
	bool interrupts_enabled;
	uint32_t generator;
	uint32_t divider;
	uint32_t mode;
	unsigned attempted;
	unsigned changed;
	bool change_baud;
	bool emptied;
	bool owned;
	int error;

	/* Finds the port the line is. */
	port = (struct drv_cdns_uart *)line;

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
	emptied = wait_transmitter_empty(port, kern_ms_to_ticks(CDNS_UART_EMPTY_WAIT_MILLISECONDS));
	if (!emptied) {
		read_line(port, &after);
		unlock_output(port, owned, interrupts_enabled);
		*actual = after.settings;
		return 0U;
	}

	/* Reads what the line is now. */
	read_line(port, &before);

	/* Works out the framing the change asks for. */
	mode = build_mode(&before, wanted, items, &attempted);

	/* A speed is changed only when the line's own speed is known and the clock gives the one asked for. */
	change_baud = false;
	generator = 0U;
	divider = 0U;
	if ((items & TTY_LINE_ITEM_BAUD) != 0 && before.baud_known) {
		error = drv_uart_cdns_divisors(port->clock_hz, wanted->baud, &generator, &divider);
		if (error == 0) {
			change_baud = true;
			attempted |= TTY_LINE_ITEM_BAUD;
		}
	}

	/* The divisors are for the undivided clock, so a changed speed clears the mode's clock select. */
	if (change_baud)
		mode &= ~CDNS_UART_MODE_CLOCK_DIVIDED;

	/* Stops the transmitter and receiver while the line is changed. */
	write_register(port, CDNS_UART_CONTROL, CDNS_UART_CONTROL_TX_DISABLE | CDNS_UART_CONTROL_RX_DISABLE);

	/* Writes the mode register, and the divisors when the speed changes. */
	write_register(port, CDNS_UART_MODE, mode);
	if (change_baud) {
		write_register(port, CDNS_UART_BAUD_GENERATOR, generator);
		write_register(port, CDNS_UART_BAUD_DIVIDER, divider);
	}

	/* Resets the transmitter and receiver, and waits for the resets to finish; enabling goes on if they do not. */
	write_register(port, CDNS_UART_CONTROL,
		       CDNS_UART_CONTROL_TX_DISABLE | CDNS_UART_CONTROL_RX_DISABLE |
		       CDNS_UART_CONTROL_TX_RESET | CDNS_UART_CONTROL_RX_RESET);
	(void)wait_resets_done(port, kern_us_to_ticks(CDNS_UART_RESET_WAIT_MICROSECONDS));

	/* Starts the transmitter and receiver, and has a byte left waiting reported after the usual time. */
	write_register(port, CDNS_UART_CONTROL, CDNS_UART_CONTROL_TX_ENABLE | CDNS_UART_CONTROL_RX_ENABLE);
	write_register(port, CDNS_UART_RX_TIMEOUT, CDNS_UART_TIMEOUT_DEFAULT);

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

/* Raises or drops DTR and RTS, leaving the other modem control bits as they are. */
static void
line_modem(
	void *line,
	int assert)
{
	struct drv_cdns_uart *port;
	bool interrupts_enabled;
	uint32_t modem_control;
	bool owned;

	/* Finds the port the line is. */
	port = (struct drv_cdns_uart *)line;

	/* Keeps the line to this processor while the register is changed. */
	owned = lock_output(port, &interrupts_enabled);

	/* Raises or drops the two lines. */
	modem_control = read_register(port, CDNS_UART_MODEM_CONTROL);
	if (assert != 0) {
		modem_control |= CDNS_UART_MODEM_DTR | CDNS_UART_MODEM_RTS;
	} else {
		modem_control &= ~(CDNS_UART_MODEM_DTR | CDNS_UART_MODEM_RTS);
	}

	/* Writes the modem control register back. */
	write_register(port, CDNS_UART_MODEM_CONTROL, modem_control);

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
	struct drv_cdns_uart *port;

	/* Finds the port the line is. */
	port = (struct drv_cdns_uart *)line;

	/* Starts the break. */
	set_break(port, true);

	/* Lets the break last, with the line and interrupts free. */
	kern_usleep_range(milliseconds * 1000U, milliseconds * 1000U + CDNS_UART_BREAK_SLACK_MICROSECONDS);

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
	struct drv_cdns_uart *port;
	struct cdns_line_state state;
	uint64_t deadline;
	uint64_t now;
	unsigned milliseconds;
	uint32_t status;
	bool emptied;

	/* Finds the port the line is. */
	port = (struct drv_cdns_uart *)line;

	/* Works out how long a full FIFO takes at the speed the line has. */
	read_line(port, &state);
	milliseconds = drv_uart_drain_milliseconds(state.settings.baud, CDNS_UART_FIFO_DEPTH);
	now = clock_ticks();
	deadline = now + kern_ms_to_ticks(milliseconds);

	/* Looks at the transmitter, sleeping a tick between looks, until it is empty or the time is up. */
	emptied = false;
	for (;;) {
		/* Stops once the FIFO is empty and the shift register has sent its character. */
		status = read_register(port, CDNS_UART_STATUS);
		if ((status & CDNS_UART_STATUS_TX_EMPTY) != 0 &&
		    (status & CDNS_UART_STATUS_TX_ACTIVE) == 0) {
			emptied = true;
			break;
		}

		/* Gives up when the time is up. */
		now = clock_ticks();
		if (now >= deadline)
			break;

		/* Lets other work run until the next look. */
		kern_thread_sleep_until(now + CDNS_UART_DRAIN_SLEEP_TICKS);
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
	struct drv_cdns_uart *port;

	/* Finds the port the line is. */
	port = (struct drv_cdns_uart *)line;

	/* Sends it the way the console's characters go: never sleeping. */
	drv_cdns_uart_putc_polled(port, byte);
}
