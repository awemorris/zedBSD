/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The common part of the USB serial adapter drivers: the transfers, the
 * worker thread, the queue of received bytes, and the terminal of each
 * port.
 *
 * One worker thread serves a port.  The completion of a transfer and the
 * terminal's operations that must not sleep only note that there is work
 * and wake the worker; the worker retires the ended transfers, hands what
 * they hold to the chip driver, moves the received bytes to the terminal,
 * and puts the next transfers on the bus.  The terminal's operations that
 * may sleep (open, close, the line, the modem lines, the break, the drain)
 * run in the caller's thread.
 */

#include <drivers/usb/usb-serial.h>
#include <drivers/usb/usb-serial-fifo.h>
#include <drivers/usb/usb.h>

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/sched-priority.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/tty.h>
#include <uapi/errno.h>

/* The time a transfer that has ended or been cancelled is given to be retired, in milliseconds. */
#define USB_SERIAL_RETIRE_MS		1000U

/* The bytes of the received queue handed to the terminal at one call. */
#define USB_SERIAL_FEED_BYTES		64U

/* The bits of a packet size that are its size; the others count the extra transactions of a microframe. */
#define USB_SERIAL_PACKET_SIZE_MASK	0x7ffU

/* The work a port's worker has to look at, set by whoever wakes it. */
#define USB_SERIAL_WORK_PENDING		0x1U

/* The pipes of a port, in the order the worker takes their ended transfers. */
#define USB_SERIAL_PIPE_IN		0U
#define USB_SERIAL_PIPE_INTERRUPT	1U
#define USB_SERIAL_PIPE_OUT		2U
#define USB_SERIAL_PIPES		3U

/*
 * One transfer of a pipe and the buffer it fills or sends.
 *
 * armed is nonzero from the moment the worker admits the transfer to the
 * bus until the worker has retired it and taken what it holds.  The port's
 * lock guards armed and sequence.
 */
struct usb_serial_transfer {
	/* The USB request block. */
	struct drv_usb_urb *urb;

	/* The bytes it fills (IN, interrupt) or sends (OUT). */
	uint8_t *buffer;

	/* Nonzero while the transfer is on the bus or ended and not yet retired by the worker. */
	unsigned armed;

	/* The order the armed transfers of the pipe were put on the bus; the lowest ends first. */
	unsigned sequence;
};

/*
 * One endpoint of the port and the transfers kept on it.
 *
 * Bulk IN keeps one or two transfers on the bus, the others one.  The
 * failure counts belong to the pipe, not to a transfer, because a stall or
 * an error of the endpoint ends every transfer queued on it.  The port's
 * lock guards the fields below the endpoint.
 */
struct usb_serial_pipe {
	/* The endpoint the transfers go to. */
	struct drv_usb_endpoint *endpoint;

	/* The transfers; the first count are used. */
	struct usb_serial_transfer transfer[DRV_USB_SERIAL_IN_QUEUE];

	/* How many transfers the pipe has; 0 for a pipe the port does not use. */
	unsigned count;

	/* The bytes of one transfer. */
	size_t size;

	/* Which pipe this is, a USB_SERIAL_PIPE_ value. */
	unsigned kind;

	/* The name the log gives the pipe. */
	const char *name;

	/* The sequence the next admitted transfer gets. */
	unsigned next_sequence;

	/* Transfers that failed in a row; a transfer that completes sets it to 0. */
	unsigned errors;

	/* Nonzero once the pipe is given up: nothing is put on the bus again. */
	unsigned dead;

	/* Nonzero while the endpoint is halted and waits for its halt to be cleared. */
	unsigned halted;
};

/*
 * One UART of a USB serial adapter.
 *
 * Allocated by drv_usb_serial_attach() and freed by a successful
 * drv_usb_serial_detach().  The lock guards the fields from work to
 * dropped (and the armed, sequence, errors, dead and halted fields of the
 * pipes' transfers); no call into the terminal, the chip driver or the USB
 * core is made with it held.
 */
struct drv_usb_serial_port {
	/* The interface the adapter's UART is on. */
	struct drv_usb_interface *interface;

	/* The device of the interface, for the chip driver's control transfers. */
	struct drv_usb_device *device;

	/* What the chip driver does for the port. */
	const struct drv_usb_serial_chip *chip;

	/* The chip driver's own state, handed back by drv_usb_serial_chip_data(). */
	void *chip_data;

	/* The terminal the port is registered as. */
	struct tty_port *tp;

	/* The worker thread, NULL before it is made and after it is collected. */
	struct thread *worker;

	/* Guards everything from here to dropped. */
	struct spinlock lock;

	/* USB_SERIAL_WORK_ bits: set when the worker is woken, cleared when it takes the work. */
	unsigned work;

	/* Nonzero from the detach on: nothing is put on the bus and the worker leaves. */
	unsigned stopping;

	/* Nonzero from the terminal's open to its close: the IN and interrupt transfers run. */
	unsigned opened;

	/* Nonzero once tty_port_withdraw() was called, so a retried detach does not call it twice. */
	unsigned withdrawn;

	/* Submissions between the check of stopping or opened and the return of the submit; stopping waits for 0. */
	unsigned submitting;

	/* The TTY_MODEM_OUTPUTS lines last driven. */
	unsigned modem_out;

	/* Nonzero while a flow-control byte waits to go ahead of the output. */
	unsigned control_pending;

	/* The flow-control byte. */
	uint8_t control_byte;

	/* The bytes of the OUT buffer taken from the terminal and not yet on the bus. */
	size_t out_held;

	/* The OUT transfers that ended without completing: their bytes were lost; logged at the detach. */
	unsigned out_failures;

	/* Nonzero while the terminal still owes room for the bytes it was last offered. */
	unsigned room_owed;

	/* Nonzero while an endpoint is halted: every transfer is stopped, the halts cleared, then resumed. */
	unsigned stalled;

	/* Received bytes dropped for want of room in the queue; logged at the detach. */
	unsigned long dropped;

	/* The pipes: bulk IN, interrupt IN, bulk OUT. */
	struct usb_serial_pipe pipe[USB_SERIAL_PIPES];

	/* The received bytes the terminal has not taken; guarded by the lock. */
	struct drv_usb_serial_fifo fifo;
};

static int usb_serial_tty_open(void *argument, const struct tty_line_settings *settings, struct tty_line_settings *actual);
static void usb_serial_tty_close(void *argument);
static unsigned usb_serial_tty_set(void *argument, const struct tty_line_settings *wanted, unsigned items, struct tty_line_settings *actual);
static int usb_serial_tty_modem(void *argument, unsigned set, unsigned clear);
static int usb_serial_tty_set_break(void *argument, int on);
static int usb_serial_tty_drain(void *argument);
static void usb_serial_tty_output_ready(void *argument);
static void usb_serial_tty_send_control(void *argument, uint8_t byte);
static void usb_serial_tty_input_room(void *argument);

/*
 * What the terminal calls for a port.
 *
 * The table is constant; the terminal passes the port back to each
 * function as its first argument.
 */
static const struct tty_port_ops usb_serial_tty_ops = {
	usb_serial_tty_open,
	usb_serial_tty_close,
	usb_serial_tty_set,
	usb_serial_tty_modem,
	usb_serial_tty_set_break,
	usb_serial_tty_drain,
	usb_serial_tty_output_ready,
	usb_serial_tty_send_control,
	usb_serial_tty_input_room
};

static int usb_serial_validate(const struct drv_usb_serial_config *config, size_t *interrupt_size);
static int usb_serial_pipe_prepare(struct drv_usb_serial_port *port, struct usb_serial_pipe *pipe, unsigned kind, const char *name, struct drv_usb_endpoint *endpoint, unsigned count, size_t size);
static void usb_serial_free(struct drv_usb_serial_port *port);
static void usb_serial_worker(void *argument);
static void usb_serial_completion(struct drv_usb_urb *urb, void *argument);
static void usb_serial_request(struct drv_usb_serial_port *port);
static int usb_serial_collect(struct drv_usb_serial_port *port, int forced);
static struct usb_serial_transfer *usb_serial_oldest_locked(struct usb_serial_pipe *pipe);
static int usb_serial_finish(struct drv_usb_serial_port *port, struct usb_serial_pipe *pipe, struct usb_serial_transfer *transfer);
static void usb_serial_pipe_failed(struct drv_usb_serial_port *port, struct usb_serial_pipe *pipe, const char *stage, int error);
static void usb_serial_update_stalled_locked(struct drv_usb_serial_port *port);
static int usb_serial_recover(struct drv_usb_serial_port *port);
static void usb_serial_feed_terminal(struct drv_usb_serial_port *port);
static struct usb_serial_transfer *usb_serial_admit(struct drv_usb_serial_port *port, struct usb_serial_pipe *pipe);
static int usb_serial_submit(struct drv_usb_serial_port *port, struct usb_serial_transfer *transfer, size_t length, unsigned flags);
static void usb_serial_submit_failed(struct drv_usb_serial_port *port, struct usb_serial_pipe *pipe, int error);
static void usb_serial_arm_pipe(struct drv_usb_serial_port *port, struct usb_serial_pipe *pipe);
static void usb_serial_send(struct drv_usb_serial_port *port);
static void usb_serial_discard_output(struct drv_usb_serial_port *port);
static void usb_serial_wait_submissions(struct drv_usb_serial_port *port);
static int usb_serial_stop_pipe(struct drv_usb_serial_port *port, struct usb_serial_pipe *pipe);
static int usb_serial_join_worker(struct drv_usb_serial_port *port);

/*
 * Makes an interface's UART a terminal.
 *
 * It allocates the port, its transfers and its worker thread, and
 * registers the terminal.  No transfer is submitted before the first
 * open.
 */
int
drv_usb_serial_attach(
	struct drv_usb_interface *interface,
	const struct drv_usb_serial_config *config,
	struct drv_usb_serial_port **result)
{
	struct drv_usb_serial_port *port;
	struct usb_serial_pipe *pipe;
	size_t interrupt_size;
	unsigned granted;
	unsigned depth;
	int error;

	/* Refuses a missing argument. */
	if (interface == NULL || config == NULL || result == NULL)
		return EINVAL;

	/* Refuses a configuration the port cannot run on. */
	interrupt_size = 0U;
	error = usb_serial_validate(config, &interrupt_size);
	if (error != 0)
		return error;

	/* Allocates the port. */
	port = kern_malloc(sizeof(*port));
	if (port == NULL)
		return ENOMEM;

	/* Starts the port with nothing running: every counter and pointer zero, the queue empty. */
	kern_memset(port, 0, sizeof(*port));
	port->interface = interface;
	port->device = drv_usb_interface_device(interface);
	port->chip = config->chip;
	port->chip_data = config->chip_data;
	spin_init(&port->lock, LOCK_RANK_DEVICE, "usb-serial");
	drv_usb_serial_fifo_init(&port->fifo);

	/* Asks for as many IN transfers on the bus as the host controller queues; one when it cannot. */
	granted = 1U;
	error = drv_usb_endpoint_set_queue_depth(config->bulk_in, DRV_USB_SERIAL_IN_QUEUE, &granted);
	depth = granted;
	if (error != 0)
		depth = 1U;
	if (depth < 1U)
		depth = 1U;
	if (depth > DRV_USB_SERIAL_IN_QUEUE)
		depth = DRV_USB_SERIAL_IN_QUEUE;

	/* The bulk IN pipe's transfers. */
	pipe = &port->pipe[USB_SERIAL_PIPE_IN];
	error = usb_serial_pipe_prepare(port, pipe, USB_SERIAL_PIPE_IN, "bulk in", config->bulk_in, depth, config->in_size);
	if (error != 0) {
		usb_serial_free(port);
		return error;
	}

	/* The bulk OUT pipe's transfer, which holds the most the terminal gives at one time. */
	pipe = &port->pipe[USB_SERIAL_PIPE_OUT];
	error = usb_serial_pipe_prepare(port, pipe, USB_SERIAL_PIPE_OUT, "bulk out", config->bulk_out, 1U, DRV_USB_SERIAL_OUT_MAX);
	if (error != 0) {
		usb_serial_free(port);
		return error;
	}

	/* The interrupt pipe's transfer, when the chip parses what the endpoint sends. */
	if (interrupt_size != 0U) {
		pipe = &port->pipe[USB_SERIAL_PIPE_INTERRUPT];
		error = usb_serial_pipe_prepare(port, pipe, USB_SERIAL_PIPE_INTERRUPT, "interrupt", config->interrupt_in, 1U, interrupt_size);
		if (error != 0) {
			usb_serial_free(port);
			return error;
		}
	}

	/* Registers the terminal; the terminal calls nothing before the first open. */
	error = tty_port_register(&usb_serial_tty_ops, port, &config->description, &port->tp);
	if (error != 0) {
		usb_serial_free(port);
		return error;
	}

	/* Makes the worker, which does nothing until it is started and woken. */
	error = kthread_create(usb_serial_worker, port, SCHED_PRIORITY_DEFAULT, &port->worker);
	if (error != 0) {
		tty_port_withdraw(port->tp);
		tty_port_release(port->tp);
		usb_serial_free(port);
		return error;
	}

	/* Starts the worker. */
	thread_start(port->worker);

	/* Succeeded: the port is registered and its worker runs. */
	*result = port;
	return 0;
}

/*
 * Takes the terminal away, stops the port and frees it.
 *
 * The terminal is withdrawn first, so none of its operations is running
 * or will come; then the transfers are stopped, the worker joined, the
 * node removed and the port freed.  A transfer that does not retire in
 * time leaves the port as it was and reports EBUSY, for the USB core to
 * call the detach again.
 */
int
drv_usb_serial_detach(
	struct drv_usb_serial_port *port)
{
	unsigned long irq;
	unsigned withdrawn;
	unsigned index;
	unsigned long dropped;
	unsigned out_failures;
	int busy;
	int error;

	/* Refuses a missing port. */
	if (port == NULL)
		return EINVAL;

	/* Notes the withdrawal, so a retried detach does not make it twice. */
	irq = spin_lock_irqsave(&port->lock);

	withdrawn = port->withdrawn;
	port->withdrawn = 1U;

	spin_unlock_irqrestore(&port->lock, irq);

	/* Takes the terminal from the driver: no operation of it runs from here on. */
	if (!withdrawn)
		tty_port_withdraw(port->tp);

	/* Tells the worker to leave and admits no more submissions. */
	irq = spin_lock_irqsave(&port->lock);

	port->stopping = 1U;

	spin_unlock_irqrestore(&port->lock, irq);

	/* Waits out a submission admitted just before, so its transfer is the one cancelled below. */
	usb_serial_wait_submissions(port);

	/* Stops every transfer of every pipe; one that does not retire keeps the port. */
	busy = 0;
	for (index = 0U;
	     index < USB_SERIAL_PIPES;
	     index++) {
		error = usb_serial_stop_pipe(port, &port->pipe[index]);
		if (error != 0)
			busy = 1;
	}
	if (busy)
		return EBUSY;

	/* Wakes the worker and waits until it has ended. */
	error = usb_serial_join_worker(port);
	if (error != 0)
		return error;

	/* Reads what was lost, to report it once before the port goes. */
	irq = spin_lock_irqsave(&port->lock);

	dropped = port->dropped;
	out_failures = port->out_failures;

	spin_unlock_irqrestore(&port->lock, irq);

	/* Logs the received bytes that were dropped for want of room. */
	if (dropped != 0UL) {
		kern_logf("usb-serial: ttyU%u: %lu received bytes were dropped for want of room\n",
			  tty_port_number(port->tp), dropped);
	}

	/* Logs the transfers to the device that failed. */
	if (out_failures != 0U) {
		kern_logf("usb-serial: ttyU%u: %u transfers to the device failed\n",
			  tty_port_number(port->tp), out_failures);
	}

	/* Removes the node, then frees the transfers and the port. */
	tty_port_release(port->tp);
	usb_serial_free(port);

	/* Succeeded: the port is gone. */
	return 0;
}

/* Reports the chip driver's state given at the attach. */
void *
drv_usb_serial_chip_data(
	const struct drv_usb_serial_port *port)
{
	/* The pointer the chip driver gave. */
	return port->chip_data;
}

/* Reports the USB device of a port, for the chip's control transfers. */
struct drv_usb_device *
drv_usb_serial_device(
	const struct drv_usb_serial_port *port)
{
	/* The device of the interface given at the attach. */
	return port->device;
}

/* Reports the number of the interface a port was attached to. */
unsigned
drv_usb_serial_interface_number(
	const struct drv_usb_serial_port *port)
{
	unsigned number;

	/* bInterfaceNumber of the interface given at the attach. */
	number = drv_usb_interface_number(port->interface);

	/* Succeeded: the number. */
	return number;
}

/*
 * Queues received bytes, all with the one error, for the terminal.
 *
 * What does not fit in the queue is dropped and counted.
 */
void
drv_usb_serial_input(
	struct drv_usb_serial_port *port,
	const uint8_t *bytes,
	size_t count,
	enum tty_line_error error)
{
	unsigned long irq;
	unsigned chunk;
	unsigned taken;
	size_t done;

	/* Puts the bytes in the queue a piece at a time, the pieces never larger than the queue. */
	done = 0U;
	while (done < count) {
		chunk = DRV_USB_SERIAL_FIFO_ENTRIES;
		if (count - done < (size_t)chunk)
			chunk = (unsigned)(count - done);

		irq = spin_lock_irqsave(&port->lock);

		taken = drv_usb_serial_fifo_put(&port->fifo, bytes + done, chunk, error);
		port->dropped += (unsigned long)(chunk - taken);

		spin_unlock_irqrestore(&port->lock, irq);

		done += chunk;
	}
}

/* Reports the modem lines the chip reads to the terminal. */
void
drv_usb_serial_status(
	struct drv_usb_serial_port *port,
	unsigned lines)
{
	/* The terminal learns the state of the input lines; bits that are not input lines are ignored. */
	tty_port_modem_status(port->tp, lines & TTY_MODEM_INPUTS);
}

/* Sleeps at least the given time, for a chip's drain. */
void
drv_usb_serial_sleep(
	unsigned milliseconds)
{
	uint64_t deadline;
	uint64_t ticks;
	uint64_t now;

	/* Nothing to wait for. */
	if (milliseconds == 0U)
		return;

	/* The wait is at least one tick, so a nonzero time is never no time. */
	ticks = kern_ms_to_ticks(milliseconds);
	if (ticks == 0U)
		ticks = 1U;
	deadline = clock_ticks() + ticks;

	/* Sleeps again after a wakeup that came before the deadline. */
	for (;;) {
		now = clock_ticks();
		if (now >= deadline)
			break;
		kern_thread_sleep_until(deadline);
	}
}

/*
 * Does one round of the worker's work.
 *
 * The ended transfers are taken first (so what arrived before a stall is
 * not lost), then a stalled endpoint is recovered, the queue goes to the
 * terminal, and the transfers that may run are put on the bus.
 */
int
drv_usb_serial_service(
	struct drv_usb_serial_port *port)
{
	unsigned long irq;
	unsigned stopping;
	unsigned stalled;
	int again;
	int retired;
	int recovered;

	/* Takes the notice of work: what is asked after this point asks for another round. */
	irq = spin_lock_irqsave(&port->lock);

	port->work = 0U;
	stopping = port->stopping;

	spin_unlock_irqrestore(&port->lock, irq);

	/* The detach has the transfers; there is nothing to do and the worker leaves. */
	if (stopping)
		return 0;

	/* Retires the transfers that ended and takes what they hold. */
	retired = usb_serial_collect(port, 0);

	/* Recovers a halted endpoint: every transfer stopped, the halt cleared. */
	irq = spin_lock_irqsave(&port->lock);

	stalled = port->stalled;

	spin_unlock_irqrestore(&port->lock, irq);
	recovered = 1;
	if (stalled)
		recovered = usb_serial_recover(port);

	/* Hands the queue to the terminal. */
	usb_serial_feed_terminal(port);

	/* Puts the IN and interrupt transfers on the bus as far as the queue's room allows. */
	usb_serial_arm_pipe(port, &port->pipe[USB_SERIAL_PIPE_IN]);
	usb_serial_arm_pipe(port, &port->pipe[USB_SERIAL_PIPE_INTERRUPT]);

	/* Sends what the terminal has written. */
	usb_serial_send(port);

	/*
	 * Another round is wanted at once when received bytes may still go to
	 * the terminal, when a stall is still to be recovered, or when a
	 * transfer did not retire; a transfer that failed to be submitted
	 * waits for the next wakeup instead, so the worker does not spin.
	 */
	again = 0;
	irq = spin_lock_irqsave(&port->lock);

	if (drv_usb_serial_fifo_used(&port->fifo) != 0U && port->room_owed == 0U)
		again = 1;
	if (port->stalled)
		again = 1;

	spin_unlock_irqrestore(&port->lock, irq);
	if (!retired)
		again = 1;
	if (!recovered)
		again = 1;

	/* Succeeded: tells the worker whether to go round again. */
	return again;
}

/*
 * Prepares the transfers of one pipe and the buffers they use.
 *
 * Whatever was made before a failure is left for usb_serial_free().
 */
static int
usb_serial_pipe_prepare(
	struct drv_usb_serial_port *port,
	struct usb_serial_pipe *pipe,
	unsigned kind,
	const char *name,
	struct drv_usb_endpoint *endpoint,
	unsigned count,
	size_t size)
{
	struct usb_serial_transfer *transfer;
	unsigned index;

	/* Describes the pipe; count is set at once so that a failure leaves what was made to be freed. */
	pipe->endpoint = endpoint;
	pipe->kind = kind;
	pipe->name = name;
	pipe->count = count;
	pipe->size = size;

	/* Allocates each transfer and the buffer it uses. */
	for (index = 0U;
	     index < count;
	     index++) {
		transfer = &pipe->transfer[index];

		/* The request block of the transfer. */
		transfer->urb = drv_usb_urb_alloc(port->device, endpoint, 0U);
		if (transfer->urb == NULL)
			return ENOMEM;

		/* The bytes it moves. */
		transfer->buffer = kern_malloc(size);
		if (transfer->buffer == NULL)
			return ENOMEM;
	}

	/* Succeeded: the pipe's transfers are ready to be submitted. */
	return 0;
}

/* Frees the port's transfers, their buffers and the port, whatever was made of them. */
static void
usb_serial_free(
	struct drv_usb_serial_port *port)
{
	struct usb_serial_pipe *pipe;
	struct usb_serial_transfer *transfer;
	unsigned kind;
	unsigned index;

	/* Frees each pipe's transfers and buffers. */
	for (kind = 0U;
	     kind < USB_SERIAL_PIPES;
	     kind++) {
		pipe = &port->pipe[kind];
		for (index = 0U;
		     index < pipe->count;
		     index++) {
			transfer = &pipe->transfer[index];
			if (transfer->urb != NULL)
				drv_usb_urb_free(transfer->urb);
			if (transfer->buffer != NULL)
				kern_free(transfer->buffer);
			transfer->urb = NULL;
			transfer->buffer = NULL;
		}
	}

	/* Frees the port itself. */
	kern_free(port);
}

/*
 * Checks what a chip driver gave: the operations the port cannot work
 * without, and the endpoints' kinds, directions and packet sizes.  Reports
 * in interrupt_size the bytes of an interrupt transfer, or 0 when the port
 * does not use the interrupt endpoint.
 */
static int
usb_serial_validate(
	const struct drv_usb_serial_config *config,
	size_t *interrupt_size)
{
	enum drv_usb_transfer_type type;
	size_t packet_size;
	int input;

	/* The chip's operations the port calls without a test. */
	if (config->chip == NULL)
		return EINVAL;
	if (config->chip->open == NULL)
		return EINVAL;
	if (config->chip->close == NULL)
		return EINVAL;
	if (config->chip->set_line == NULL)
		return EINVAL;
	if (config->chip->set_modem == NULL)
		return EINVAL;
	if (config->chip->input == NULL)
		return EINVAL;

	/* The bulk endpoints are both given. */
	if (config->bulk_in == NULL)
		return EINVAL;
	if (config->bulk_out == NULL)
		return EINVAL;

	/* The bulk IN endpoint is a bulk endpoint of the input direction. */
	type = drv_usb_endpoint_type(config->bulk_in);
	if (type != DRV_USB_TRANSFER_BULK)
		return EINVAL;
	input = drv_usb_endpoint_is_input(config->bulk_in);
	if (!input)
		return EINVAL;

	/* The bulk OUT endpoint is a bulk endpoint of the output direction. */
	type = drv_usb_endpoint_type(config->bulk_out);
	if (type != DRV_USB_TRANSFER_BULK)
		return EINVAL;
	input = drv_usb_endpoint_is_input(config->bulk_out);
	if (input)
		return EINVAL;

	/* An IN transfer is whole packets, so the device never sends more than the buffer holds. */
	packet_size = drv_usb_endpoint_max_packet_size(config->bulk_in);
	packet_size &= USB_SERIAL_PACKET_SIZE_MASK;
	if (packet_size == 0U)
		return EINVAL;
	if (config->in_size == 0U)
		return EINVAL;
	if (config->in_size > DRV_USB_SERIAL_IN_MAX)
		return EINVAL;
	if (config->in_size % packet_size != 0U)
		return EINVAL;

	/* The OUT endpoint's packet size must not be 0 either; the device's descriptor is untrusted. */
	packet_size = drv_usb_endpoint_max_packet_size(config->bulk_out);
	packet_size &= USB_SERIAL_PACKET_SIZE_MASK;
	if (packet_size == 0U)
		return EINVAL;

	/* No interrupt endpoint, or a chip with nothing to parse from it, leaves the interrupt pipe out. */
	*interrupt_size = 0U;
	if (config->interrupt_in == NULL)
		return 0;
	if (config->chip->interrupt == NULL)
		return 0;

	/* The interrupt endpoint is an interrupt endpoint of the input direction. */
	type = drv_usb_endpoint_type(config->interrupt_in);
	if (type != DRV_USB_TRANSFER_INTERRUPT)
		return EINVAL;
	input = drv_usb_endpoint_is_input(config->interrupt_in);
	if (!input)
		return EINVAL;

	/* An interrupt transfer is one packet, so a packet longer than the buffer never arrives. */
	packet_size = drv_usb_endpoint_max_packet_size(config->interrupt_in);
	packet_size &= USB_SERIAL_PACKET_SIZE_MASK;
	if (packet_size == 0U)
		return EINVAL;
	if (packet_size < DRV_USB_SERIAL_INTERRUPT_MAX)
		packet_size = DRV_USB_SERIAL_INTERRUPT_MAX;
	*interrupt_size = packet_size;

	/* Succeeded: the configuration can run. */
	return 0;
}

/*
 * The terminal's first open: readies the chip, then lets the transfers run.
 *
 * The queue starts empty and the failure counts at zero, so a port that was
 * held back when it was closed receives again.
 */
static int
usb_serial_tty_open(
	void *argument,
	const struct tty_line_settings *settings,
	struct tty_line_settings *actual)
{
	struct drv_usb_serial_port *port;
	unsigned long irq;
	unsigned index;
	int error;

	/* The port the terminal was registered with. */
	port = argument;

	/* Readies the chip: the line applied, input about to start. */
	error = port->chip->open(port, settings, actual);
	if (error != 0)
		return error;

	/* Starts the port afresh: empty queue, nothing owed to the terminal, no endpoint halted, no failures counted. */
	irq = spin_lock_irqsave(&port->lock);

	drv_usb_serial_fifo_clear(&port->fifo);
	port->room_owed = 0U;
	port->stalled = 0U;
	port->modem_out = 0U;
	for (index = 0U;
	     index < USB_SERIAL_PIPES;
	     index++) {
		port->pipe[index].errors = 0U;
		port->pipe[index].halted = 0U;
	}

	/* opened lets the worker put the IN and interrupt transfers on the bus. */
	port->opened = 1U;

	spin_unlock_irqrestore(&port->lock, irq);

	/* Wakes the worker to submit the transfers. */
	usb_serial_request(port);

	/* Succeeded: the port receives. */
	return 0;
}

/* The terminal's last close: stops the IN and interrupt transfers, empties the queue and quiets the chip. */
static void
usb_serial_tty_close(
	void *argument)
{
	struct drv_usb_serial_port *port;
	unsigned long irq;
	int error;

	/* The port the terminal was registered with. */
	port = argument;

	/* opened is cleared so that no transfer is admitted from here on. */
	irq = spin_lock_irqsave(&port->lock);

	port->opened = 0U;

	spin_unlock_irqrestore(&port->lock, irq);

	/* Waits out a submission admitted just before, so its transfer is the one cancelled below. */
	usb_serial_wait_submissions(port);

	/* Stops the IN transfers; a pipe whose transfer does not retire is given up and logged. */
	error = usb_serial_stop_pipe(port, &port->pipe[USB_SERIAL_PIPE_IN]);
	if (error != 0) {
		kern_logf("usb-serial: ttyU%u: the bulk in transfer did not retire (%d)\n",
			  tty_port_number(port->tp), error);
	}

	/* Stops the interrupt transfer the same way. */
	error = usb_serial_stop_pipe(port, &port->pipe[USB_SERIAL_PIPE_INTERRUPT]);
	if (error != 0) {
		kern_logf("usb-serial: ttyU%u: the interrupt transfer did not retire (%d)\n",
			  tty_port_number(port->tp), error);
	}

	/* Discards what was received and not taken. */
	irq = spin_lock_irqsave(&port->lock);

	drv_usb_serial_fifo_clear(&port->fifo);

	spin_unlock_irqrestore(&port->lock, irq);

	/* Quiets the chip. */
	port->chip->close(port);
}

/* The terminal changes the line: the chip applies what it can and reports every item. */
static unsigned
usb_serial_tty_set(
	void *argument,
	const struct tty_line_settings *wanted,
	unsigned items,
	struct tty_line_settings *actual)
{
	struct drv_usb_serial_port *port;
	unsigned changed;

	/* The port the terminal was registered with. */
	port = argument;

	/* The chip applies the items. */
	changed = port->chip->set_line(port, wanted, items, actual);

	/* Succeeded: the items the chip changed. */
	return changed;
}

/* The terminal raises and drops DTR and RTS; a line named in both is dropped. */
static int
usb_serial_tty_modem(
	void *argument,
	unsigned set,
	unsigned clear)
{
	struct drv_usb_serial_port *port;
	unsigned long irq;
	unsigned previous;
	unsigned lines;
	int error;

	/* The port the terminal was registered with. */
	port = argument;

	/* Works out the lines to drive: the ones raised, then the ones dropped, which win. */
	irq = spin_lock_irqsave(&port->lock);

	previous = port->modem_out;
	lines = (previous | (set & TTY_MODEM_OUTPUTS)) & ~clear & TTY_MODEM_OUTPUTS;
	port->modem_out = lines;

	spin_unlock_irqrestore(&port->lock, irq);

	/* The chip drives them. */
	error = port->chip->set_modem(port, lines);
	if (error != 0) {
		/* The lines were not driven: the record is what they were. */
		irq = spin_lock_irqsave(&port->lock);

		port->modem_out = previous;

		spin_unlock_irqrestore(&port->lock, irq);

		return error;
	}

	/* Succeeded: the chip drives the lines. */
	return 0;
}

/* The terminal starts or ends a break, when the chip can. */
static int
usb_serial_tty_set_break(
	void *argument,
	int on)
{
	struct drv_usb_serial_port *port;
	int error;

	/* The port the terminal was registered with. */
	port = argument;

	/* A chip that cannot break says so. */
	if (port->chip->set_break == NULL)
		return ENOTSUP;

	/* The chip starts or ends the break. */
	error = port->chip->set_break(port, on);
	if (error != 0)
		return error;

	/* Succeeded: the break is as asked. */
	return 0;
}

/*
 * The terminal waits until what the port took has left the wire: the OUT
 * transfer first, then the chip's own transmitter in the time that is
 * left.
 */
static int
usb_serial_tty_drain(
	void *argument)
{
	struct drv_usb_serial_port *port;
	unsigned long irq;
	uint64_t total_ticks;
	uint64_t deadline;
	uint64_t remaining_ticks;
	uint64_t now;
	unsigned remaining_ms;
	unsigned busy;
	int error;

	/* The port the terminal was registered with, and the deadline of the whole drain. */
	port = argument;
	total_ticks = kern_ms_to_ticks(DRV_USB_SERIAL_DRAIN_MS);
	deadline = clock_ticks() + total_ticks;

	/* Waits a millisecond at a time while a transfer is on the bus or holds bytes not yet sent. */
	for (;;) {
		irq = spin_lock_irqsave(&port->lock);

		busy = port->pipe[USB_SERIAL_PIPE_OUT].transfer[0].armed;
		if (port->out_held != 0U)
			busy = 1U;

		spin_unlock_irqrestore(&port->lock, irq);
		if (!busy)
			break;

		/* The transfer did not end in time. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Waits a millisecond. */
		drv_usb_serial_sleep(1U);
	}

	/* The chip has nothing of its own to wait for. */
	if (port->chip->drain == NULL)
		return 0;

	/* The time that is left, in milliseconds, in the proportion of the ticks left to the ticks of the whole. */
	now = clock_ticks();
	remaining_ticks = 0U;
	if (deadline > now)
		remaining_ticks = deadline - now;
	remaining_ms = 0U;
	if (total_ticks != 0U) {
		if (remaining_ticks > UINT64_MAX / DRV_USB_SERIAL_DRAIN_MS)
			remaining_ms = DRV_USB_SERIAL_DRAIN_MS;
		else
			remaining_ms = (unsigned)(remaining_ticks * DRV_USB_SERIAL_DRAIN_MS / total_ticks);
	}

	/* The chip waits for its transmitter. */
	error = port->chip->drain(port, remaining_ms);
	if (error != 0)
		return error;

	/* Succeeded: everything taken has left the wire. */
	return 0;
}

/* The terminal has output for the port; wakes the worker to take it. */
static void
usb_serial_tty_output_ready(
	void *argument)
{
	struct drv_usb_serial_port *port;

	/* The worker takes the output the next time it runs. */
	port = argument;
	usb_serial_request(port);
}

/* The terminal has a flow-control byte to send ahead of the output; wakes the worker to send it. */
static void
usb_serial_tty_send_control(
	void *argument,
	uint8_t byte)
{
	struct drv_usb_serial_port *port;
	unsigned long irq;

	/* The port the terminal was registered with. */
	port = argument;

	/* The byte waits for the next transfer to go first; a newer byte replaces one still waiting. */
	irq = spin_lock_irqsave(&port->lock);

	port->control_byte = byte;
	port->control_pending = 1U;

	spin_unlock_irqrestore(&port->lock, irq);

	/* The worker sends it the next time it runs. */
	usb_serial_request(port);
}

/*
 * The terminal has room again: the bytes it was offered and did not take
 * are no longer owed room, so the worker offers the queue again and, with
 * room in the queue, takes more from the device.
 */
static void
usb_serial_tty_input_room(
	void *argument)
{
	struct drv_usb_serial_port *port;
	unsigned long irq;

	/* The port the terminal was registered with. */
	port = argument;

	/* The terminal no longer owes room; a call that comes while the worker is inside tty_port_input() is kept. */
	irq = spin_lock_irqsave(&port->lock);

	port->room_owed = 0U;

	spin_unlock_irqrestore(&port->lock, irq);

	/* The worker offers the queue again. */
	usb_serial_request(port);
}

/*
 * The worker's thread: rounds of drv_usb_serial_service() until the
 * detach, sleeping when a round finds nothing more to do.
 */
static void
usb_serial_worker(
	void *argument)
{
	struct drv_usb_serial_port *port;
	unsigned long irq;
	unsigned stopping;
	unsigned work;
	int again;

	/* Until the detach. */
	port = argument;
	again = 0;
	for (;;) {
		/* The detach and the work asked for since the last round. */
		irq = spin_lock_irqsave(&port->lock);

		stopping = port->stopping;
		work = port->work;

		spin_unlock_irqrestore(&port->lock, irq);

		/* The detach stops the transfers and joins the worker. */
		if (stopping)
			return;

		/* Nothing asked and nothing left: sleeps until a wakeup (one sent just before is kept). */
		if (work == 0U && !again) {
			kern_thread_block();
			continue;
		}

		/* One round. */
		again = drv_usb_serial_service(port);
	}
}

/* Notes that a transfer ended (any context; it does not sleep) and wakes the worker. */
static void
usb_serial_completion(
	struct drv_usb_urb *urb,
	void *argument)
{
	struct drv_usb_serial_port *port;

	(void)urb;

	/* The worker retires the transfer; this only wakes it. */
	port = argument;
	usb_serial_request(port);
}

/* Asks the worker for a round and wakes it (any context; it does not sleep). */
static void
usb_serial_request(
	struct drv_usb_serial_port *port)
{
	struct thread *worker;
	unsigned long irq;

	/* The request, and the worker to wake. */
	irq = spin_lock_irqsave(&port->lock);

	port->work |= USB_SERIAL_WORK_PENDING;
	worker = port->worker;

	spin_unlock_irqrestore(&port->lock, irq);

	/* A worker not made yet finds the request when it first runs. */
	if (worker != NULL)
		kern_thread_wakeup(worker);
}

/*
 * Retires the transfers that ended, pipe by pipe, each in the order it
 * was put on the bus.  With forced set every armed transfer is retired
 * whether or not it has ended (the caller cancelled them).  Returns 0 when
 * a transfer did not retire in time, and 1 otherwise.
 */
static int
usb_serial_collect(
	struct drv_usb_serial_port *port,
	int forced)
{
	struct usb_serial_transfer *transfer;
	struct usb_serial_pipe *pipe;
	enum drv_usb_urb_status status;
	unsigned long irq;
	unsigned dead;
	unsigned kind;
	unsigned index;
	int all_retired;
	int retired;

	/* Each pipe in turn. */
	all_retired = 1;
	for (kind = 0U;
	     kind < USB_SERIAL_PIPES;
	     kind++) {
		pipe = &port->pipe[kind];

		/* A pipe given up has nothing taken from it; the detach stops what is left. */
		irq = spin_lock_irqsave(&port->lock);

		dead = pipe->dead;

		spin_unlock_irqrestore(&port->lock, irq);
		if (dead)
			continue;

		/* The pipe's armed transfers, the oldest first, as far as they have ended. */
		for (index = 0U;
		     index < pipe->count;
		     index++) {
			irq = spin_lock_irqsave(&port->lock);

			transfer = usb_serial_oldest_locked(pipe);

			spin_unlock_irqrestore(&port->lock, irq);

			/* No transfer is on the bus. */
			if (transfer == NULL)
				break;

			/* A transfer still on the bus is left for its completion. */
			if (!forced) {
				status = drv_usb_urb_status(transfer->urb);
				if (status == DRV_USB_URB_PENDING)
					break;
				if (status == DRV_USB_URB_IDLE)
					break;
			}

			/* Takes the transfer; one that does not retire stops the pipe's turn. */
			retired = usb_serial_finish(port, pipe, transfer);
			if (!retired) {
				all_retired = 0;
				break;
			}
		}
	}

	/* Succeeded: whether every transfer taken retired. */
	return all_retired;
}

/* Finds the armed transfer of a pipe that was put on the bus first; NULL when none is armed.  The port's lock is held. */
static struct usb_serial_transfer *
usb_serial_oldest_locked(
	struct usb_serial_pipe *pipe)
{
	struct usb_serial_transfer *oldest;
	unsigned index;
	unsigned distance;

	/* The armed transfer whose sequence comes before the others', counted around the wrap of the sequence. */
	oldest = NULL;
	for (index = 0U;
	     index < pipe->count;
	     index++) {
		if (!pipe->transfer[index].armed)
			continue;
		if (oldest == NULL) {
			oldest = &pipe->transfer[index];
			continue;
		}

		distance = oldest->sequence - pipe->transfer[index].sequence;
		if (distance < 0x80000000U)
			oldest = &pipe->transfer[index];
	}

	/* Succeeded: the oldest armed transfer, or none. */
	return oldest;
}

/*
 * Retires one transfer that ended or was cancelled and acts on how it
 * ended: the bytes of a completed IN or interrupt transfer go to the chip
 * driver, a stall halts the pipe, and any other failure counts against it.
 * Returns 0 when the transfer did not retire in time (it stays armed and
 * the failure counts), 1 otherwise.
 */
static int
usb_serial_finish(
	struct drv_usb_serial_port *port,
	struct usb_serial_pipe *pipe,
	struct usb_serial_transfer *transfer)
{
	enum drv_usb_urb_status status;
	unsigned long irq;
	size_t actual;
	int error;

	/* The transfer retires before its buffer is read. */
	error = drv_usb_urb_drain(transfer->urb, USB_SERIAL_RETIRE_MS);
	if (error != 0) {
		usb_serial_pipe_failed(port, pipe, "retire", error);
		return 0;
	}

	/* How the transfer ended, and how many bytes came. */
	status = drv_usb_urb_status(transfer->urb);
	actual = drv_usb_urb_actual_length(transfer->urb);
	if (actual > pipe->size)
		actual = pipe->size;

	/* The transfer is off the bus; an OUT transfer that did not complete lost its bytes, which is counted. */
	irq = spin_lock_irqsave(&port->lock);

	transfer->armed = 0U;
	if (pipe->kind == USB_SERIAL_PIPE_OUT && status != DRV_USB_URB_COMPLETE)
		port->out_failures++;

	spin_unlock_irqrestore(&port->lock, irq);

	/* What the transfer ended with. */
	switch (status) {
	case DRV_USB_URB_COMPLETE:
		/* A transfer that completes ends the run of failures. */
		irq = spin_lock_irqsave(&port->lock);

		pipe->errors = 0U;

		spin_unlock_irqrestore(&port->lock, irq);

		/* The bytes go to the chip driver, which parses them and hands them on. */
		if (pipe->kind == USB_SERIAL_PIPE_IN) {
			port->chip->input(port, transfer->buffer, actual);
		} else if (pipe->kind == USB_SERIAL_PIPE_INTERRUPT) {
			if (actual > DRV_USB_SERIAL_INTERRUPT_MAX)
				actual = DRV_USB_SERIAL_INTERRUPT_MAX;
			port->chip->interrupt(port, transfer->buffer, actual);
		}
		break;
	case DRV_USB_URB_CANCELLED:
		/* Cancelled by the close, the detach or a recovery, which decide what comes next. */
		break;
	case DRV_USB_URB_DISCONNECTED:
		/* The device is gone: the pipe takes no more transfers; the detach follows. */
		irq = spin_lock_irqsave(&port->lock);

		pipe->dead = 1U;

		spin_unlock_irqrestore(&port->lock, irq);
		break;
	case DRV_USB_URB_STALL:
		/* The endpoint is halted: the port stops every transfer, clears the halt and goes on. */
		irq = spin_lock_irqsave(&port->lock);

		pipe->halted = 1U;
		port->stalled = 1U;

		spin_unlock_irqrestore(&port->lock, irq);
		usb_serial_pipe_failed(port, pipe, "stall", (int)status);
		break;
	default:
		/* A timeout or a bus error: the transfer is tried again, up to a limit. */
		usb_serial_pipe_failed(port, pipe, "transfer", (int)status);
		break;
	}

	/* Succeeded: the transfer is off the bus. */
	return 1;
}

/*
 * Counts one more failed transfer against a pipe and gives the pipe up,
 * logging it once, when too many failed in a row.
 */
static void
usb_serial_pipe_failed(
	struct drv_usb_serial_port *port,
	struct usb_serial_pipe *pipe,
	const char *stage,
	int error)
{
	unsigned long irq;
	unsigned errors;
	unsigned given_up;

	/* One more failure; the pipe is given up when the failures in a row pass the limit. */
	given_up = 0U;
	irq = spin_lock_irqsave(&port->lock);

	pipe->errors++;
	errors = pipe->errors;
	if (errors > DRV_USB_SERIAL_ERRORS_MAX && !pipe->dead) {
		/* A pipe given up has no halt to clear, so a stall does not wait for it. */
		pipe->dead = 1U;
		pipe->halted = 0U;
		usb_serial_update_stalled_locked(port);
		given_up = 1U;
	}

	spin_unlock_irqrestore(&port->lock, irq);

	/* Logged once, when the pipe is given up. */
	if (given_up) {
		kern_logf("usb-serial: ttyU%u: the %s pipe stopped at %s after %u failures in a row (%d)\n",
			  tty_port_number(port->tp), pipe->name, stage, errors, error);
	}
}

/* Sets stalled from the pipes: some pipe still halted that is not given up.  The port's lock is held. */
static void
usb_serial_update_stalled_locked(
	struct drv_usb_serial_port *port)
{
	unsigned kind;

	/* A halt waits to be cleared as long as a live pipe is halted. */
	port->stalled = 0U;
	for (kind = 0U;
	     kind < USB_SERIAL_PIPES;
	     kind++) {
		if (port->pipe[kind].halted && !port->pipe[kind].dead)
			port->stalled = 1U;
	}
}

/*
 * Recovers from a halted endpoint.
 *
 * A halt can be cleared only when no transfer of the interface is on the
 * bus, so every armed transfer is cancelled and retired first (those that
 * completed meanwhile still give their bytes to the chip driver), then the
 * halted pipes are cleared.  A step that fails counts against the pipe and
 * leaves the recovery to be tried again at the next round, until the pipe
 * is given up.  Returns 1 when no live pipe is halted any more and 0 when
 * the recovery has to be tried again.
 */
static int
usb_serial_recover(
	struct drv_usb_serial_port *port)
{
	struct usb_serial_transfer *transfer;
	struct usb_serial_pipe *pipe;
	unsigned long irq;
	unsigned armed;
	unsigned halted;
	unsigned kind;
	unsigned index;
	unsigned stalled;
	int retired;
	int error;

	/* Cancels every transfer that is on the bus. */
	for (kind = 0U;
	     kind < USB_SERIAL_PIPES;
	     kind++) {
		pipe = &port->pipe[kind];
		for (index = 0U;
		     index < pipe->count;
		     index++) {
			transfer = &pipe->transfer[index];

			irq = spin_lock_irqsave(&port->lock);

			armed = transfer->armed;

			spin_unlock_irqrestore(&port->lock, irq);

			/* A cancel of a transfer that already ended reports an error that does not matter. */
			if (armed)
				(void)drv_usb_urb_cancel(transfer->urb);
		}
	}

	/* Retires them all, whether or not they ended. */
	retired = usb_serial_collect(port, 1);
	if (!retired)
		return 0;

	/* Clears the halt of each pipe that is halted, once. */
	for (kind = 0U;
	     kind < USB_SERIAL_PIPES;
	     kind++) {
		pipe = &port->pipe[kind];

		irq = spin_lock_irqsave(&port->lock);

		halted = pipe->halted;
		if (pipe->dead)
			halted = 0U;

		spin_unlock_irqrestore(&port->lock, irq);
		if (!halted)
			continue;

		/* The endpoint's halt is cleared on the device and the host controller. */
		error = drv_usb_endpoint_clear_halt(pipe->endpoint);
		if (error != 0) {
			usb_serial_pipe_failed(port, pipe, "clear halt", error);
			continue;
		}

		irq = spin_lock_irqsave(&port->lock);

		pipe->halted = 0U;

		spin_unlock_irqrestore(&port->lock, irq);
	}

	/* The port runs again once no live pipe is halted. */
	irq = spin_lock_irqsave(&port->lock);

	usb_serial_update_stalled_locked(port);
	stalled = port->stalled;

	spin_unlock_irqrestore(&port->lock, irq);

	/* Over when nothing is halted; otherwise the next round tries again. */
	if (stalled)
		return 0;

	/* Succeeded: every halt that could be cleared was. */
	return 1;
}

/*
 * Hands the received bytes to the terminal, a run of one error at a time.
 *
 * room_owed is raised before the terminal is offered the bytes: the
 * terminal may call input_room while it is still inside tty_port_input(),
 * and that call must not be lost to a flag raised after it returns.
 */
static void
usb_serial_feed_terminal(
	struct drv_usb_serial_port *port)
{
	uint8_t bytes[USB_SERIAL_FEED_BYTES];
	enum tty_line_error error;
	unsigned long irq;
	unsigned length;
	size_t taken;
	int all_taken;

	/* One run after another until the queue is empty or the terminal takes less than it is offered. */
	for (;;) {
		/* The oldest run, and the debt of room that starts with the offer. */
		irq = spin_lock_irqsave(&port->lock);

		length = drv_usb_serial_fifo_peek(&port->fifo, bytes, USB_SERIAL_FEED_BYTES, &error);
		if (length != 0U)
			port->room_owed = 1U;

		spin_unlock_irqrestore(&port->lock, irq);

		/* The queue is empty. */
		if (length == 0U)
			break;

		/* The terminal takes as many as it has room for. */
		taken = tty_port_input(port->tp, bytes, length, error);
		if (taken > length)
			taken = length;

		/* What was taken leaves the queue; room is owed no more when all of it was. */
		all_taken = 0;
		irq = spin_lock_irqsave(&port->lock);

		drv_usb_serial_fifo_drop(&port->fifo, (unsigned)taken);
		if (taken == length) {
			port->room_owed = 0U;
			all_taken = 1;
		}

		spin_unlock_irqrestore(&port->lock, irq);

		/* The terminal is full: input_room brings the worker back when it has room. */
		if (!all_taken)
			break;
	}
}

/*
 * Admits a transfer of a pipe to the bus when the port is in a state to
 * run it: not stopping, not halted, the pipe not given up, a transfer free,
 * and, for the IN and interrupt pipes, the port open.  An IN transfer is
 * admitted only when the queue has room for every byte of the transfers
 * on the bus and of this one, and the terminal owes no room.  The admission
 * counts the submission in progress, so that the close and the detach wait
 * for it.  Returns the transfer, or NULL.
 */
static struct usb_serial_transfer *
usb_serial_admit(
	struct drv_usb_serial_port *port,
	struct usb_serial_pipe *pipe)
{
	struct usb_serial_transfer *free_transfer;
	struct usb_serial_transfer *admitted;
	unsigned long irq;
	unsigned armed;
	unsigned index;
	int may;

	/* Decides under the lock, so the close and the detach see the admission or none. */
	admitted = NULL;
	irq = spin_lock_irqsave(&port->lock);

	for (;;) {
		/* The detach, a halt, or a pipe given up admits nothing. */
		if (port->stopping)
			break;
		if (port->stalled)
			break;
		if (pipe->dead)
			break;

		/* IN and interrupt transfers run only between the open and the close. */
		if (pipe->kind != USB_SERIAL_PIPE_OUT && !port->opened)
			break;

		/* A transfer that is free, and how many are on the bus. */
		free_transfer = NULL;
		armed = 0U;
		for (index = 0U;
		     index < pipe->count;
		     index++) {
			if (pipe->transfer[index].armed)
				armed++;
			else if (free_transfer == NULL)
				free_transfer = &pipe->transfer[index];
		}
		if (free_transfer == NULL)
			break;

		/* An IN transfer waits for room in the queue and for the terminal to be ready for more. */
		if (pipe->kind == USB_SERIAL_PIPE_IN) {
			if (port->room_owed)
				break;
			may = drv_usb_serial_fifo_may_arm(&port->fifo, armed, (unsigned)pipe->size);
			if (!may)
				break;
		}

		/* The transfer is on the bus from here, and the submission counts until the submit returns. */
		free_transfer->armed = 1U;
		free_transfer->sequence = pipe->next_sequence;
		pipe->next_sequence++;
		port->submitting++;
		admitted = free_transfer;
		break;
	}

	spin_unlock_irqrestore(&port->lock, irq);

	/* Succeeded: the transfer admitted, if any. */
	return admitted;
}

/*
 * Describes an admitted transfer and puts it on the bus, then ends the
 * submission the admission counted.  A transfer that cannot be submitted is
 * off the bus again.  Returns 0 or the error of the setup or the submit.
 */
static int
usb_serial_submit(
	struct drv_usb_serial_port *port,
	struct usb_serial_transfer *transfer,
	size_t length,
	unsigned flags)
{
	unsigned long irq;
	int error;

	/* Describes the transfer, then hands it to the host controller. */
	error = drv_usb_urb_setup(transfer->urb, transfer->buffer, length, flags, 0U, usb_serial_completion, port);
	if (error == 0)
		error = drv_usb_urb_submit(transfer->urb);

	/* The submission is over; a transfer that is not on the bus is not armed. */
	irq = spin_lock_irqsave(&port->lock);

	port->submitting--;
	if (error != 0)
		transfer->armed = 0U;

	spin_unlock_irqrestore(&port->lock, irq);

	/* Reports why the transfer is not on the bus. */
	if (error != 0)
		return error;

	/* Succeeded: the transfer is on the bus. */
	return 0;
}

/*
 * Acts on a transfer that could not be put on the bus: a device that is
 * gone gives the pipe up, a halted endpoint stops the port for a recovery,
 * and any other failure counts against the pipe and is left for the next
 * wakeup.
 */
static void
usb_serial_submit_failed(
	struct drv_usb_serial_port *port,
	struct usb_serial_pipe *pipe,
	int error)
{
	unsigned long irq;

	/* The device is gone: the pipe takes nothing more. */
	if (error == ENODEV) {
		irq = spin_lock_irqsave(&port->lock);

		pipe->dead = 1U;

		spin_unlock_irqrestore(&port->lock, irq);
		return;
	}

	/* The endpoint is halted and was not cleared: every transfer is stopped and the halt cleared. */
	if (error == EPIPE) {
		irq = spin_lock_irqsave(&port->lock);

		pipe->halted = 1U;
		port->stalled = 1U;

		spin_unlock_irqrestore(&port->lock, irq);
	}

	/* Counts against the pipe; a failure that is not a halt is tried again at the next wakeup. */
	usb_serial_pipe_failed(port, pipe, "submit", error);
}

/* Puts as many transfers of an IN or interrupt pipe on the bus as the port admits. */
static void
usb_serial_arm_pipe(
	struct drv_usb_serial_port *port,
	struct usb_serial_pipe *pipe)
{
	struct usb_serial_transfer *transfer;
	int error;

	/* One transfer after another until none is admitted or one fails. */
	for (;;) {
		transfer = usb_serial_admit(port, pipe);
		if (transfer == NULL)
			break;

		/* The transfer ends at a short packet, so the bytes of a partly filled buffer come at once. */
		error = usb_serial_submit(port, transfer, pipe->size, DRV_USB_URB_SHORT_OK);
		if (error != 0) {
			usb_serial_submit_failed(port, pipe, error);
			break;
		}
	}
}

/*
 * Sends what the terminal has written.
 *
 * The OUT transfer carries a pending flow-control byte first, then the
 * output the terminal gives.  Bytes that could not be put on the bus are
 * kept for the next try; when the pipe is given up they are dropped, and
 * the output is taken and dropped so that writers never wait for it.
 */
static void
usb_serial_send(
	struct drv_usb_serial_port *port)
{
	struct usb_serial_transfer *transfer;
	struct usb_serial_pipe *pipe;
	unsigned long irq;
	unsigned stopping;
	unsigned stalled;
	unsigned dead;
	unsigned armed;
	unsigned control;
	uint8_t control_byte;
	size_t held;
	size_t taken;
	int error;

	/* The state that decides whether anything is sent now. */
	pipe = &port->pipe[USB_SERIAL_PIPE_OUT];
	transfer = &pipe->transfer[0];
	irq = spin_lock_irqsave(&port->lock);

	stopping = port->stopping;
	stalled = port->stalled;
	dead = pipe->dead;
	armed = transfer->armed;
	held = port->out_held;

	spin_unlock_irqrestore(&port->lock, irq);

	/* The detach has the transfers, and a halt is recovered first. */
	if (stopping)
		return;
	if (stalled)
		return;

	/* A pipe given up sends nothing: what the terminal gives is dropped so the writers go on. */
	if (dead) {
		usb_serial_discard_output(port);
		return;
	}

	/* A transfer is on the bus; its end brings the worker back for the next one. */
	if (armed)
		return;

	/* Forms the next transfer, unless bytes from a failed submission are still held. */
	if (held == 0U) {
		/* The flow-control byte goes first. */
		irq = spin_lock_irqsave(&port->lock);

		control = port->control_pending;
		control_byte = port->control_byte;
		port->control_pending = 0U;

		spin_unlock_irqrestore(&port->lock, irq);
		held = 0U;
		if (control) {
			transfer->buffer[0] = control_byte;
			held = 1U;
		}

		/* The output follows, as much as the buffer holds. */
		taken = tty_port_output_take(port->tp, transfer->buffer + held, DRV_USB_SERIAL_OUT_MAX - held);
		held += taken;

		/* Nothing to send. */
		if (held == 0U)
			return;

		/* The bytes are the port's from here; a submission that fails keeps them for the next try. */
		irq = spin_lock_irqsave(&port->lock);

		port->out_held = held;

		spin_unlock_irqrestore(&port->lock, irq);
	}

	/* Admits the transfer; a halt or the detach that came meanwhile keeps the bytes for later. */
	transfer = usb_serial_admit(port, pipe);
	if (transfer == NULL)
		return;

	/* Puts the bytes on the bus. */
	error = usb_serial_submit(port, transfer, held, 0U);
	if (error != 0) {
		usb_serial_submit_failed(port, pipe, error);

		/* A pipe given up cannot send what it holds. */
		irq = spin_lock_irqsave(&port->lock);

		if (pipe->dead) {
			port->out_held = 0U;
			port->out_failures++;
		}

		spin_unlock_irqrestore(&port->lock, irq);
		return;
	}

	/* The bytes are on the bus. */
	irq = spin_lock_irqsave(&port->lock);

	port->out_held = 0U;

	spin_unlock_irqrestore(&port->lock, irq);
}

/* Takes the terminal's output and throws it away, until it has none; for a pipe that is given up. */
static void
usb_serial_discard_output(
	struct drv_usb_serial_port *port)
{
	uint8_t scrap[USB_SERIAL_FEED_BYTES];
	unsigned long irq;
	size_t taken;

	/* The flow-control byte is dropped with the rest. */
	irq = spin_lock_irqsave(&port->lock);

	port->control_pending = 0U;
	port->out_held = 0U;

	spin_unlock_irqrestore(&port->lock, irq);

	/* The terminal's output is taken, so that a writer waiting for room is woken, and not sent. */
	for (;;) {
		taken = tty_port_output_take(port->tp, scrap, sizeof(scrap));
		if (taken == 0U)
			break;
	}
}

/* Waits until no submission is between its admission and the return of its submit. */
static void
usb_serial_wait_submissions(
	struct drv_usb_serial_port *port)
{
	unsigned long irq;
	unsigned submitting;

	/* Gives the CPU away until the submissions are over. */
	for (;;) {
		irq = spin_lock_irqsave(&port->lock);

		submitting = port->submitting;

		spin_unlock_irqrestore(&port->lock, irq);
		if (submitting == 0U)
			break;
		kern_thread_yield();
	}
}

/*
 * Cancels the armed transfers of a pipe and waits for each to retire.
 *
 * A transfer that retires is off the bus.  One that does not gives its pipe
 * up, since its buffer may still be in use.  Returns 0, or the error of the
 * first transfer that did not retire.
 */
static int
usb_serial_stop_pipe(
	struct drv_usb_serial_port *port,
	struct usb_serial_pipe *pipe)
{
	struct usb_serial_transfer *transfer;
	enum drv_usb_urb_status status;
	unsigned long irq;
	unsigned armed;
	unsigned index;
	int first_error;
	int error;

	/* Each transfer on the bus is cancelled while it is pending, then retired. */
	first_error = 0;
	for (index = 0U;
	     index < pipe->count;
	     index++) {
		transfer = &pipe->transfer[index];

		irq = spin_lock_irqsave(&port->lock);

		armed = transfer->armed;

		spin_unlock_irqrestore(&port->lock, irq);
		if (!armed)
			continue;

		/* A transfer that has not ended is cancelled. */
		status = drv_usb_urb_status(transfer->urb);
		if (status == DRV_USB_URB_PENDING)
			(void)drv_usb_urb_cancel(transfer->urb);

		/* The transfer retires; what it held is not wanted. */
		error = drv_usb_urb_drain(transfer->urb, USB_SERIAL_RETIRE_MS);
		if (error != 0) {
			/* The pipe is given up: its buffer may still be the host controller's. */
			irq = spin_lock_irqsave(&port->lock);

			pipe->dead = 1U;

			spin_unlock_irqrestore(&port->lock, irq);
			if (first_error == 0)
				first_error = error;
			continue;
		}

		/* The transfer is off the bus. */
		irq = spin_lock_irqsave(&port->lock);

		transfer->armed = 0U;

		spin_unlock_irqrestore(&port->lock, irq);
	}

	/* Reports a transfer that is still the host controller's. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: no transfer of the pipe is on the bus. */
	return 0;
}

/* Wakes the worker, which sees the detach and leaves, and collects its end. */
static int
usb_serial_join_worker(
	struct drv_usb_serial_port *port)
{
	struct thread *worker;
	unsigned long irq;
	int error;

	/* The worker, if one is still there. */
	irq = spin_lock_irqsave(&port->lock);

	worker = port->worker;

	spin_unlock_irqrestore(&port->lock, irq);
	if (worker == NULL)
		return 0;

	/* The worker cannot wait for itself. */
	if (worker == curthread)
		return EBUSY;

	/* Wakes it; it sees the detach and leaves. */
	kern_thread_wakeup(worker);

	/* Waits until it has ended, then collects its end. */
	kern_thread_wait_exit(worker);
	error = thread_wait(worker, NULL);
	if (error != 0)
		return error;

	/* The worker is gone; no completion wakes it any more. */
	irq = spin_lock_irqsave(&port->lock);

	port->worker = NULL;

	spin_unlock_irqrestore(&port->lock, irq);

	/* Succeeded: the worker has ended. */
	return 0;
}
