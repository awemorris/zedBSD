/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A disk that loses bytes when it cannot write them back, for tests, as the
 * system does: after the failure the lost bytes read as the last ones that
 * reached the disk, and each open description of the file is told of it once.
 * A description opened before anybody was told sees it too; one opened later
 * does not.  A failure that only passes loses nothing and is told to nobody
 * else.
 *
 * Only the files of one directory whose name is 16 hexadecimal digits (the
 * bytes of the changes) are watched.  Link with --wrap=open,--wrap=close, and
 * pass each fsync of the program to disk_fake_fsync from the wrapper of
 * fsync (--wrap=fsync).
 */

#ifndef TESTS_REMOTE_DISK_FAKE_H
#define TESTS_REMOTE_DISK_FAKE_H

#include <stdint.h>

/* Watches the files of directory, and has the next times flushes fail with error, losing lose_size bytes from lose_from. */
void disk_fake_arm(const char *directory, int error, uint64_t lose_from, uint64_t lose_size, unsigned times);
void disk_fake_write_back(void);		/* the system writes back by itself now: an armed failure that loses bytes happens, and nobody is told yet */
void disk_fake_reset(void);			/* forgets the files, the descriptors and the plan */
unsigned disk_fake_failures(void);		/* flushes that were told of a failure since the last reset */
int disk_fake_fsync(int descriptor);		/* 0, or -1 with errno, like fsync */

#endif
