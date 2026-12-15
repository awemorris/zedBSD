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

/* The shape and speed of a serial line. */
struct tty_line_settings {
	unsigned char_bits;
	unsigned stop_bits;
	enum tty_line_parity parity;
	uint32_t baud;
};

/* The items of struct tty_line_settings, as bits. */
#define TTY_LINE_ITEM_CHAR_BITS	0x1U
#define TTY_LINE_ITEM_STOP_BITS	0x2U
#define TTY_LINE_ITEM_PARITY	0x4U
#define TTY_LINE_ITEM_BAUD	0x8U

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
