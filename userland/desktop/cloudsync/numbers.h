/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The numbers of folders the kernel was told, kept until the machine stops, so
 * that a program whose working directory is in the mount goes on when another
 * daemon takes the mount over.
 *
 * The kernel keeps a working directory only as the number it was given.  The
 * table is a file in the runtime directory: the boot's value on its first line,
 * then a line per folder told, "<number> <encoded object>".  It is not synced
 * to the disk, since a machine that stops takes the mounts with it.  A table
 * that cannot be read or written is given up; the folders then answer as if
 * there had never been one.
 */

#ifndef CLOUDSYNC_NUMBERS_H
#define CLOUDSYNC_NUMBERS_H

#include <stdint.h>

struct cl_account;
struct cl_numbers;

int cl_numbers_open(const char *path, const char *boot, struct cl_account *account, struct cl_numbers **numbers);	/* gives the kept numbers back to the tree and writes the table anew; before the first request is served, without the account's lock */
void cl_numbers_note(struct cl_numbers *numbers, uint64_t node, const char *object);	/* before the number is answered, without a lock; NULL numbers: nothing. Any thread */
void cl_numbers_close(struct cl_numbers *numbers);		/* the table stays */

#endif
