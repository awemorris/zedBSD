/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The base ABI version: one integer that names the interface between a
 * built program and the base system it runs on (libc symbols that headers
 * make a program refer to, structure layouts, system call numbers and
 * meanings, ioctl requests).  A package records the version of the base it
 * was built against; the package manager refuses to install it on an older
 * base.
 *
 * The version is raised by one, in the same change, whenever the base adds
 * or changes an interface that a program built against the new headers can
 * need.  Adding a function that no existing header macro or inline refers
 * to does not raise it; when in doubt, raise it.  It is never lowered.
 * Version 1 is the base that did not publish a version.
 *
 * The running system publishes the value as the sysctl kern.abiversion and
 * as the file /usr/share/zedbsd/abi-version, which is made from this
 * header.  The kernel build includes this header too, so it holds no other
 * declarations and needs no other header.
 */

#ifndef KERN_ABI_H
#define KERN_ABI_H

#define KERN_ABI_VERSION 2

#endif
