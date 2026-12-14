/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_ROBUST_H
#define KERN_KERN_ROBUST_H

/*
 * Marks the robust mutexes the calling thread still holds as owner-died
 * and wakes one waiter of each, then forgets the registration.  Called by
 * the thread itself while its address space is still the one the list
 * lives in; it may fault and sleep, so it holds no lock.
 */
void robust_release_current(void);

#endif
