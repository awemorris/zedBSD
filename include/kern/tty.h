/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_TTY_H
#define KERN_KERN_TTY_H

#include <stddef.h>
#include <stdint.h>
#include <uapi/types.h>

struct file;
struct process;
struct file_ops;
struct tty;

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
int
tty_console_init(void);

void
tty_console_input_event(
	uint32_t event);
#endif

/*
 * Holds the keyboard away from the console while a graphical display owns
 * the screen: a GPU display lease holds it from its claim to its
 * release, so what is typed into the display (a password at the graphical
 * login) is not also read, or echoed, by the text console.  Holds nest.
 * The serial console's input is not held.
 */
void
tty_console_input_hold(void);

void
tty_console_input_unhold(void);

/*
 * Feeds one character to the active console.
 *
 * A keyboard reports which key moved and the console works out what that
 * means; a serial line carries the character itself, already decided by the
 * terminal at the other end.  This is the way in for the second kind, and
 * it runs the same line discipline the first kind ends up in, so that what
 * arrives over a cable and what arrives from a keyboard are read alike.
 *
 * Safe to call from an interrupt.
 */
void
tty_console_input_byte(
	uint8_t byte);

/* The parity a serial line sends and checks. */
enum tty_line_parity {
	TTY_LINE_PARITY_NONE,
	TTY_LINE_PARITY_EVEN,
	TTY_LINE_PARITY_ODD
};

/* What went wrong with a byte a serial line received. */
enum tty_line_error {
	TTY_LINE_ERROR_NONE,
	TTY_LINE_ERROR_PARITY,
	TTY_LINE_ERROR_FRAMING,
	TTY_LINE_ERROR_BREAK,
	TTY_LINE_ERROR_OVERRUN
};

/*
 * How a serial line holds back the sender at the other end, and is held
 * back by it, in hardware.  TTY_LINE_FLOW_RTSCTS: the line lowers RTS
 * while it has no room and sends only while CTS is raised.  Software flow
 * control (IXON, IXOFF) is the terminal's own and is not a line setting.
 */
enum tty_line_flow {
	TTY_LINE_FLOW_NONE,
	TTY_LINE_FLOW_RTSCTS
};

/* The shape and speed of a serial line. */
struct tty_line_settings {
	unsigned char_bits;
	unsigned stop_bits;
	enum tty_line_parity parity;
	uint32_t baud;

	/*
	 * The hardware flow control.  A console's serial line has none: the
	 * terminal layer reports TTY_LINE_FLOW_NONE for it whatever its
	 * driver wrote here.
	 */
	enum tty_line_flow flow;
};

/* The items of struct tty_line_settings, as bits. */
#define TTY_LINE_ITEM_CHAR_BITS	0x1U
#define TTY_LINE_ITEM_STOP_BITS	0x2U
#define TTY_LINE_ITEM_PARITY	0x4U
#define TTY_LINE_ITEM_BAUD	0x8U
#define TTY_LINE_ITEM_FLOW	0x10U

/*
 * What the driver of the console's serial line does for the terminal.
 *
 * line is the pointer the driver registered.  Every operation but
 * send_control is called from process context with no lock held, one
 * at a time.
 */
struct tty_line_ops {
	/* Reads the line's present settings from the hardware. */
	void (*get)(void *line, struct tty_line_settings *actual);

	/*
	 * Changes the items named in items to their values in wanted, once
	 * the transmitter has sent what it holds, and reports in actual every
	 * item as the hardware now has it.  An item the hardware cannot take
	 * is left as it was.  Returns the items it changed.
	 */
	unsigned (*set)(void *line, const struct tty_line_settings *wanted, unsigned items, struct tty_line_settings *actual);

	/* Raises DTR and RTS when assert is nonzero, and drops them otherwise. */
	void (*modem)(void *line, int assert);

	/* Sends a break for about the given time, sleeping while it lasts. */
	void (*send_break)(void *line, unsigned milliseconds);

	/* Waits a bounded time for the transmitter to empty: 0, or ETIMEDOUT. */
	int (*drain)(void *line);

	/* Sends one byte; never sleeps, and may be called from an interrupt. */
	void (*send_control)(void *line, uint8_t byte);
};

/*
 * Gives the console's terminals the serial line they are shown on.
 *
 * Called once, from process context, after the line's input has started.
 * The terminals' line settings become what get reports.
 */
void
tty_console_set_line(
	const struct tty_line_ops *ops,
	void *line);

/*
 * Feeds one byte the console's serial line received, with the error the
 * line reported for it (TTY_LINE_ERROR_NONE for none).
 *
 * Safe to call from an interrupt.
 */
void
tty_console_input_byte_status(
	uint8_t byte,
	enum tty_line_error error);

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
/* Counts an open of the console or one of its terminals. */
void
tty_console_line_open(void);

/* Counts a close of the console or one of its terminals. */
void
tty_console_line_close(void);

/*
 * The modem lines of a serial port, as bits.  The values are those of the
 * TIOCM_ bits that <termios.h> names, so that the two need no table.
 * DTR and RTS are driven by the computer; CTS, DCD, RI and DSR are read.
 *
 * Values referenced: FreeBSD 15.0 sys/sys/ttycom.h and Linux 7.2
 * include/uapi/asm-generic/termios.h (TIOCM_DTR, TIOCM_RTS, TIOCM_CTS,
 * TIOCM_CAR, TIOCM_RNG, TIOCM_DSR), which agree.
 */
#define TTY_MODEM_DTR		0x002U
#define TTY_MODEM_RTS		0x004U
#define TTY_MODEM_CTS		0x020U
#define TTY_MODEM_DCD		0x040U
#define TTY_MODEM_RI		0x080U
#define TTY_MODEM_DSR		0x100U
#define TTY_MODEM_OUTPUTS	(TTY_MODEM_DTR | TTY_MODEM_RTS)
#define TTY_MODEM_INPUTS	(TTY_MODEM_CTS | TTY_MODEM_DCD | TTY_MODEM_RI | TTY_MODEM_DSR)

/*
 * The most serial ports at once, /dev/ttyU0 to /dev/ttyU15.  The memory of
 * a port, once made, is kept for the next port of the same number.
 */
#define TTY_PORT_MAX		16U

/*
 * The node of a serial port: its name's stem (the port's number follows
 * it), the device number of /dev/ttyU0 (the minor number is the port's
 * number), and the node's mode and group (dialer).
 */
#define TTY_PORT_NAME		"ttyU"
#define TTY_PORT_DEVICE_BASE	0x001c0000U
#define TTY_PORT_NODE_MODE	0660U
#define TTY_PORT_NODE_GROUP	68U

/*
 * The bytes written to a port and not yet taken by its driver that the
 * port holds; a writer waits for room beyond them.
 */
#define TTY_PORT_OUTPUT_MAX	4096U

/* What a port's driver can do, beyond the line settings every port takes. */
#define TTY_PORT_CAN_BREAK	0x1U	/* sends a break */
#define TTY_PORT_CAN_RTSCTS	0x2U	/* takes TTY_LINE_FLOW_RTSCTS */

/*
 * A serial port made a terminal by tty_port_register().
 *
 * The terminal layer owns it: the driver holds the pointer from the
 * registration until tty_port_release(), and the memory is never freed,
 * since a process may keep the terminal as its controlling terminal.
 */
struct tty_port;

/*
 * A port as its driver describes it at registration.  Copied: the driver
 * need not keep it, nor the strings it points to.
 */
struct tty_port_description {
	/*
	 * The driver's name, for the log, such as "usb-pl2303"; not NULL.
	 * Cut at 15 characters.
	 */
	const char *driver;

	/*
	 * What the port is and where, for the log, such as "PL2303 HX at
	 * usb1 port 2"; NULL for nothing.  Cut at 47 characters.
	 */
	const char *detail;

	/* The lowest speed the port takes, in bits per second: 1 or more. */
	uint32_t baud_min;

	/* The highest speed the port takes: baud_min or more. */
	uint32_t baud_max;

	/* What the port can do: TTY_PORT_CAN_ bits. */
	unsigned capabilities;
};

/*
 * What a serial port's driver does for its terminal.
 *
 * port is the pointer the driver registered.  open, close, set, modem,
 * set_break and drain are called from process context with no spinlock
 * held, one at a time for a port (the terminal holds the port's mutex),
 * and may sleep.  output_ready, send_control and input_room never sleep,
 * may be called at any time from any thread with no spinlock of the
 * terminal held, also from inside the driver's own call of
 * tty_port_input() or tty_port_output_take(), and may run at the same
 * time as one of the sleeping operations.  None of them is called once
 * tty_port_withdraw() has returned.  Every operation is present (none is
 * NULL).
 */
struct tty_port_ops {
	/*
	 * Readies the hardware on the first open: every item of settings is
	 * applied, actual reports what the hardware took (as set does), and
	 * input starts.  The modem lines are left down; the terminal raises
	 * them afterwards.  Returns 0, or EIO when the hardware does not
	 * answer (the open fails with that error and close is not called).
	 */
	int (*open)(void *port, const struct tty_line_settings *settings, struct tty_line_settings *actual);

	/*
	 * Stops input and quiets the hardware after the last close.  The
	 * output was drained before.  Called once for each open that
	 * succeeded.
	 */
	void (*close)(void *port);

	/*
	 * Changes the items named in items (TTY_LINE_ITEM_ bits, FLOW
	 * included) to their values in wanted, once the transmitter has sent
	 * what it holds, and reports in actual every item as the hardware now
	 * has it.  An item the hardware cannot take is left as it was.
	 * Returns the items it changed.
	 */
	unsigned (*set)(void *port, const struct tty_line_settings *wanted, unsigned items, struct tty_line_settings *actual);

	/*
	 * Raises the TTY_MODEM_OUTPUTS bits of set and drops those of clear;
	 * a bit in both is dropped.  Other bits are ignored.  Returns 0, or
	 * EIO when the hardware does not answer.
	 */
	int (*modem)(void *port, unsigned set, unsigned clear);

	/*
	 * Starts a break when on is nonzero and ends it otherwise.  Returns
	 * 0, ENOTSUP for a port without TTY_PORT_CAN_BREAK, or EIO.
	 */
	int (*set_break)(void *port, int on);

	/*
	 * Waits a bounded time until what the driver took has left the wire.
	 * Returns 0, or ETIMEDOUT when the time ran out first.
	 */
	int (*drain)(void *port);

	/* Tells the driver that tty_port_output_take() has bytes for it. */
	void (*output_ready)(void *port);

	/*
	 * Sends one flow-control byte (VSTOP, VSTART) ahead of the output not
	 * yet sent.  A byte not yet sent is replaced by the next one.
	 */
	void (*send_control)(void *port, uint8_t byte);

	/*
	 * Tells the driver that the terminal has room again after
	 * tty_port_input() took fewer bytes than it was offered.
	 */
	void (*input_room)(void *port);
};

/*
 * Makes a serial port a terminal, /dev/ttyU<N> with N the lowest free
 * number, and logs it.
 *
 * Input: ops, the driver's operations, kept until the withdrawal; port,
 * the driver's pointer handed back to ops (may be NULL); description,
 * copied; result, where the port goes.  None but port may be NULL.
 * Output: 0 and *result on success; on an error nothing is registered and
 * *result is not written.
 * Precondition: process context, no spinlock held.
 * Errors: EINVAL for a NULL argument, a NULL driver name, or a
 * description with baud_min of 0 or above baud_max; ENOSPC when
 * TTY_PORT_MAX ports are in use (a withdrawn port whose files are still
 * open counts); ENOMEM; or the error of registering the node.
 * Reference: POSIX.1-2024 XBD 11.1 (General Terminal Interface).
 * Untrusted input: none; the description comes from the driver.
 */
int
tty_port_register(
	const struct tty_port_ops *ops,
	void *port,
	const struct tty_port_description *description,
	struct tty_port **result);

/*
 * Reports N of /dev/ttyU<N>, 0 to TTY_PORT_MAX - 1.
 *
 * Input: tp, a registered port not yet released; not NULL.
 * Output: the number; nothing is written.
 * Precondition: none; any context.
 * Errors: none.
 * Untrusted input: none.
 */
unsigned
tty_port_number(
	const struct tty_port *tp);

/*
 * Gives the driver the output written to the terminal, the oldest bytes
 * first, and wakes the writers waiting for room.
 *
 * Input: tp, a registered port; buffer, room for capacity bytes (may be
 * NULL only when capacity is 0); capacity, any size.
 * Output: the bytes copied into buffer, and their number, which is 0 when
 * none is waiting, while output is stopped (IXON, TCOOFF), and after the
 * withdrawal.  The bytes returned are no longer the terminal's.
 * Precondition: process context, no spinlock of the driver held.
 * Errors: none.
 * Untrusted input: none.
 */
size_t
tty_port_output_take(
	struct tty_port *tp,
	uint8_t *buffer,
	size_t capacity);

/*
 * Runs received bytes through the terminal's line discipline, one at a
 * time, and reports how many it took.
 *
 * A byte is taken only when the input queue surely has room for all it
 * may become (TTY_PORT_INPUT_COST_MAX bytes, and in canonical mode one
 * more for the line's end), so a byte taken is never dropped for want of
 * room.  It stops at the first byte that does not fit while a reader will
 * make room (a raw queue, a canonical queue holding a completed line),
 * and then calls the driver's input_room once room has come, which may be
 * before it returns.  A canonical queue that is full without a completed
 * line takes the bytes and lets the line discipline drop them, as a
 * console does, since no reader would ever make room.  While no file is
 * open, and after the withdrawal, every byte is taken and dropped.
 *
 * Input: tp, a registered port; bytes, count received bytes (may be NULL
 * only when count is 0); error, what the hardware reported for every one
 * of them (TTY_LINE_ERROR_NONE for none).
 * Output: the number of bytes taken, 0 to count; the rest are the
 * driver's to offer again after input_room.
 * Precondition: process context, no spinlock of the driver held.  It may
 * echo, so it may call the driver's output_ready and send_control.
 * Errors: none.
 * Reference: POSIX.1-2024 XBD 11.1.5, 11.1.6 and 11.2.2 (input
 * processing, canonical and non-canonical mode, IGNPAR and PARMRK).
 * Untrusted input: the bytes are the remote end's; any value is a byte
 * of data, and the count is bounded by count.
 */
size_t
tty_port_input(
	struct tty_port *tp,
	const uint8_t *bytes,
	size_t count,
	enum tty_line_error error);

/*
 * Tells the terminal the state of the modem lines the port reads.
 *
 * A rise of DCD wakes the opens waiting for the carrier; a fall while
 * CLOCAL is clear hangs the terminal up.
 *
 * Input: tp, a registered port; lines, the TTY_MODEM_INPUTS bits now
 * raised (other bits are ignored).
 * Output: none.
 * Precondition: process context, no spinlock of the driver held.
 * Errors: none.
 * Reference: POSIX.1-2024 XBD 11.1.10 (Modem Disconnect), XBD 11.2.4
 * (CLOCAL).
 * Untrusted input: lines come from the hardware; any value is valid.
 */
void
tty_port_modem_status(
	struct tty_port *tp,
	unsigned lines);

/*
 * Takes the port from its driver, for a device that is gone or going.
 *
 * It hangs the terminal up (SIGHUP and SIGCONT to the foreground group of
 * its session, which loses the terminal), wakes every sleeper, and returns
 * once no operation of the driver is running or will be called.  The node
 * stays until tty_port_release(); its open files read 0 and fail writes
 * and ioctls with EIO.
 *
 * Input: tp, a registered port not withdrawn before; not NULL.
 * Output: none.
 * Precondition: process context, no spinlock held, and not from inside an
 * operation of the port's driver.  It may sleep for as long as a running
 * sleeping operation takes.
 * Errors: none.
 * Reference: POSIX.1-2024 XBD 11.1.10 (Modem Disconnect).
 * Untrusted input: none.
 */
void
tty_port_withdraw(
	struct tty_port *tp);

/*
 * Removes the node of a withdrawn port and logs it.
 *
 * tp is not used by the driver afterwards; the number becomes free once
 * every file of the port is closed.
 *
 * Input: tp, a port withdrawn by tty_port_withdraw(); not NULL.
 * Output: none.
 * Precondition: process context, no spinlock held.
 * Errors: none.
 * Untrusted input: none.
 */
void
tty_port_release(
	struct tty_port *tp);

unsigned
tty_vt_count(void);

unsigned
tty_vt_active(void);

int
tty_vt_activate(
	unsigned vt);

ssize_t
tty_vt_read(
	unsigned vt,
	struct file *file,
	void *buffer,
	size_t size);

ssize_t
tty_vt_write(
	unsigned vt,
	struct file *file,
	const void *buffer,
	size_t size);

int
tty_vt_ioctl(
	unsigned vt,
	struct file *file,
	unsigned long request,
	uintptr_t argument);

int
tty_vt_poll(
	unsigned vt,
	struct file *file,
	short events,
	short *revents);

ssize_t
tty_console_read(
	struct file *f,
	void *b,
	size_t n);

ssize_t
tty_console_write(
	struct file *f,
	const void *b,
	size_t n);

int
tty_console_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument);

int
tty_console_poll(
	struct file *file,
	short events,
	short *revents);

/*
 * The object an O_ASYNC owner of a terminal's file is told the readiness
 * of: the terminal itself, which every input path names when it queues a
 * byte.  None for a console that does not exist.
 */
const void *
tty_vt_async_key(
	unsigned vt);

const void *
tty_controlling_async_key(
	void);

void
tty_attach_console(
	struct process *process);

void
tty_detach_process(
	struct process *process);

/*
 * The controlling terminal, which /dev/tty names.
 *
 * A process without one gets ENXIO rather than a descriptor that never
 * answers, so that a caller can fall back to standard input.
 */
int
tty_controlling_open(
	struct file *file);

ssize_t
tty_controlling_read(
	struct file *file,
	void *buffer,
	size_t size);

ssize_t
tty_controlling_write(
	struct file *file,
	const void *buffer,
	size_t size);

int
tty_controlling_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument);

int
tty_controlling_poll(
	struct file *file,
	short events,
	short *revents);

/*
 * The most pseudo terminals at once.  A desktop with many Terminal windows
 * and tabs, each with an SSH session, needs more than 8, or a new Terminal
 * fails with ENOSPC.  Each pair is about 9 KiB of the
 * kernel's static memory, so the 32-bit boards with little memory (PC-98,
 * X68000, i386) keep fewer, and a machine of a few MiB fewer still.
 */
#ifndef TTY_PTY_MAX
#if CONFIG_KERN_SMALL_MEMORY
#define TTY_PTY_MAX 4U
#elif defined(KERN_USER_ABI_LP64)
#define TTY_PTY_MAX 64U
#else
#define TTY_PTY_MAX 16U
#endif
#endif

int
tty_pty_register(void);

int
tty_pty_exists(
	unsigned index);

/*
 * The device number (st_rdev) of a terminal, as its node under /dev shows
 * it, or zero when the terminal has no node of its own.
 */
uint32_t
tty_device_number(
	const struct tty *tty);

unsigned
tty_pty_snapshot(
	unsigned *indices,
	unsigned capacity);

/*
 * Who a pseudo terminal belongs to.  The node under /dev/pts is made afresh
 * on every lookup, so its ownership is kept with the terminal and read back
 * through these rather than stored in the node.
 */
int
tty_pty_attr_get(
	unsigned index,
	uid_t *uid,
	gid_t *gid,
	mode_t *mode);

int
tty_pty_attr_set(
	unsigned index,
	const uid_t *uid,
	const gid_t *gid,
	const mode_t *mode);

extern const struct file_ops tty_pty_slave_file_ops;

#ifdef KERN_TTY_TEST
int
tty_test_vlnext_ixon(void);
#endif
#endif

#endif
