/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of the MODE and time columns of the ipcs report.
 */

#ifndef IPCS_FORMAT_H
#define IPCS_FORMAT_H

#include <stddef.h>
#include <stdint.h>

/*
 * The size of the buffer ipcs_format_mode fills: the eleven MODE
 * characters, the access-method character and the terminating NUL.
 */
#define IPCS_MODE_SIZE	13

/* Writes the eleven MODE characters, the access-method character and a NUL for one facility ('q', 'm', 's'). */
void ipcs_format_mode(char out[IPCS_MODE_SIZE], char kind, uint32_t mode, uint32_t send_waiters, uint32_t receive_waiters);

/* Writes " no-entry" for 0, otherwise the local time as hours:minutes:seconds. */
void ipcs_format_time(char *out, size_t size, int64_t seconds);

#endif
