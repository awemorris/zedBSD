/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_UAPI_TERMIOS_H
#define KERN_UAPI_TERMIOS_H

#include <stdint.h>
#include <uapi/ioctl.h>

#define VINTR	0
#define VQUIT	1
#define VERASE	2
#define VKILL	3
#define VEOF	4
#define VTIME	5
#define VMIN	6
#define VSTART	7
#define VSTOP	8
#define VSUSP	9
#define VEOL	10
#define VWERASE	11
#define VLNEXT	12
#define VREPRINT	13

#define IGNBRK	0x00000001U
#define BRKINT	0x00000002U
#define ICRNL	0x00000004U
#define INLCR	0x00000008U
#define IGNCR	0x00000010U
#define IXON	0x00000020U
#define IXOFF	0x00000040U
#define ISTRIP	0x00000080U
#define IGNPAR	0x00000100U
#define PARMRK	0x00000200U
#define INPCK	0x00000400U
#define IXANY	0x00000800U

#define OPOST	0x00000001U
#define ONLCR	0x00000002U
#define OCRNL	0x00000004U
#define ONOCR	0x00000008U
#define ONLRET	0x00000010U

/*
 * The XSI fill and delay settings.  Output here needs no fill characters
 * or delays, so the bits are carried and reported unchanged, as CSTOPB is.
 */
#define OFILL	0x00000020U
#define OFDEL	0x00000040U
#define NLDLY	0x00000100U
#define NL0	0x00000000U
#define NL1	0x00000100U
#define CRDLY	0x00000600U
#define CR0	0x00000000U
#define CR1	0x00000200U
#define CR2	0x00000400U
#define CR3	0x00000600U
#define TABDLY	0x00001800U
#define TAB0	0x00000000U
#define TAB1	0x00000800U
#define TAB2	0x00001000U
#define TAB3	0x00001800U
#define BSDLY	0x00002000U
#define BS0	0x00000000U
#define BS1	0x00002000U
#define VTDLY	0x00004000U
#define VT0	0x00000000U
#define VT1	0x00004000U
#define FFDLY	0x00008000U
#define FF0	0x00000000U
#define FF1	0x00008000U

#define CREAD	0x00000001U
#define CS8	0x00000002U
#define CLOCAL	0x00000004U
#define HUPCL	0x00000008U
#define CS5	0x00000010U
#define CS6	0x00000020U
#define CS7	0x00000040U
#define CSIZE	(CS5 | CS6 | CS7 | CS8)
#define PARENB	0x00000080U
#define PARODD	0x00000100U

/*
 * Two stop bits rather than one.  The terminals this system drives do not
 * vary the framing, so the bit is carried and reported unchanged; a
 * program that sets and reads back the line settings still sees what it
 * asked for, which is what makes the setting worth having a name.
 */
#define CSTOPB	0x00000200U

#define ECHO	0x00000001U
#define ECHOE	0x00000002U
#define ECHOK	0x00000004U
#define ECHONL	0x00000008U
#define ICANON	0x00000010U
#define IEXTEN	0x00000020U
#define ISIG	0x00000040U
#define NOFLSH	0x00000080U
#define TOSTOP	0x00000100U
#define ECHOCTL	0x00000200U

/*
 * With ECHO, the kill character erases the whole line from the screen, one
 * character at a time as the erase character does, in place of ECHOK's new
 * line.  It is not POSIX; BSD and Linux give it this value.
 */
#define ECHOKE	0x00000400U

#define B0	0U
#define B50	50U
#define B75	75U
#define B110	110U
#define B134	134U
#define B150	150U
#define B200	200U
#define B300	300U
#define B600	600U
#define B1200	1200U
#define B1800	1800U
#define B2400	2400U
#define B4800	4800U
#define B9600	9600U
#define B19200	19200U
#define B38400	38400U
#define B57600	57600U
#define B115200	115200U
#define B230400	230400U

#define TCSANOW	0
#define TCSADRAIN	1
#define TCSAFLUSH	2
#define TCIFLUSH	0
#define TCOFLUSH	1
#define TCIOFLUSH	2
#define TCOOFF	0
#define TCOON	1
#define TCIOFF	2
#define TCION	3

#define KERN_TTY_IOC_GROUP	't'
#define TCGETS	_IOR(KERN_TTY_IOC_GROUP, 1, struct termios)
#define TCSETS	_IOW(KERN_TTY_IOC_GROUP, 2, struct termios)
#define TCSETSW	_IOW(KERN_TTY_IOC_GROUP, 3, struct termios)
#define TCSETSF	_IOW(KERN_TTY_IOC_GROUP, 4, struct termios)
#define TIOCGWINSZ	_IOR(KERN_TTY_IOC_GROUP, 5, struct winsize)
#define TIOCSWINSZ	_IOW(KERN_TTY_IOC_GROUP, 6, struct winsize)
#define TIOCGPGRP	_IOR(KERN_TTY_IOC_GROUP, 7, int32_t)
#define TIOCSPGRP	_IOW(KERN_TTY_IOC_GROUP, 8, int32_t)
#define TIOCSCTTY	_IO(KERN_TTY_IOC_GROUP, 9)
#define TIOCNOTTY	_IO(KERN_TTY_IOC_GROUP, 10)
#define TIOCFLUSH	_IOW(KERN_TTY_IOC_GROUP, 11, int32_t)
#define TIOCGPTN	_IOR(KERN_TTY_IOC_GROUP, 12, uint32_t)
#define TIOCSPTLCK	_IOW(KERN_TTY_IOC_GROUP, 13, int32_t)
#define TIOCGSID	_IOR(KERN_TTY_IOC_GROUP, 14, int32_t)
#define TCSBRK	_IOW(KERN_TTY_IOC_GROUP, 15, int32_t)
#define TCXONC	_IOW(KERN_TTY_IOC_GROUP, 16, int32_t)
#define TIOCDRAIN	_IO(KERN_TTY_IOC_GROUP, 17)

typedef uint32_t tcflag_t;
typedef uint8_t cc_t;
typedef uint32_t speed_t;

#define NCCS	20
struct termios {
	tcflag_t c_iflag;
	tcflag_t c_oflag;
	tcflag_t c_cflag;
	tcflag_t c_lflag;
	cc_t c_cc[NCCS];
	speed_t c_ispeed;
	speed_t c_ospeed;
};

struct winsize {
	uint16_t ws_row;
	uint16_t ws_col;
	uint16_t ws_xpixel;
	uint16_t ws_ypixel;
};

#endif
