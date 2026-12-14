/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_POSIX_MQ_H
#define KERN_KERN_POSIX_MQ_H

#include <stdint.h>

struct process;

/* Removes every message-queue notification the process registered. */
void posix_mq_process_exit(struct process *process);

#endif
