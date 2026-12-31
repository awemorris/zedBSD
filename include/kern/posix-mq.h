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
struct system_mqueue_info;

/* Removes every message-queue notification the process registered. */
void posix_mq_process_exit(struct process *process);

/* The message-queue system call; the first argument selects the operation. */
intptr_t sys_posix_mq_call(const uintptr_t args[6]);

/*
 * Describes the named queue in slot index of the name table, for the system
 * device.
 *
 * Takes the table lock itself and releases it before returning, so the
 * caller may copy the answer out.  info is filled whole (every byte is set)
 * with the queue's owner, mode, shape, message count and the sum of the
 * queued messages' lengths.  Returns 0; ENXIO when the slot holds no queue;
 * ENOENT when index is past the last slot.
 */
int posix_mq_describe(uint32_t index, struct system_mqueue_info *info);

#endif
