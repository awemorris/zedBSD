/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PC's CMOS clock, which runs while the machine is off.
 */

#ifndef KERN_DRIVERS_PLATFORM_PCAT_CMOS_CLOCK_H
#define KERN_DRIVERS_PLATFORM_PCAT_CMOS_CLOCK_H

#include <stdint.h>

/*
 * Sets the PC's CMOS clock; see kern_clock_rtc_write_fn.  Gives ERANGE for
 * a year outside 2000 to 2099, ENODEV without the clock, and EIO when it
 * does not keep what was written.
 */
int drv_pcat_cmos_clock_write(uint64_t unix_seconds);

#endif
