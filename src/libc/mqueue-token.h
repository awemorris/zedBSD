/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the parts of the message queue wrapper that need no system call:
 * the token a SIGEV_THREAD registration carries through the kernel, and the
 * conversion between the public and the kernel's queue attributes.
 */

#ifndef LIBC_MQUEUE_TOKEN_H
#define LIBC_MQUEUE_TOKEN_H

#include <mqueue.h>
#include <stdint.h>
#include <uapi/posix-mq.h>

/* The number of SIGEV_THREAD registrations one process holds at a time. */
#define LIBC_MQ_NOTIFY_MAX 64U

/* The token's generation occupies the bits above this one. */
#define LIBC_MQ_TOKEN_GENERATION_SHIFT 16U

/* The token's slot, counted from 1, occupies the byte at this bit. */
#define LIBC_MQ_TOKEN_SLOT_SHIFT 8U

/* The generation is 16 bits wide. */
#define LIBC_MQ_TOKEN_GENERATION_MASK 0xffffU

/* Makes the token of a registration: its generation and its slot. */
uint32_t __mq_token_make(unsigned slot, uint32_t generation);

/* Splits a token into its slot and generation.  0, or -1 when it is not a token this library made. */
int __mq_token_split(uint64_t token, unsigned *slot, uint32_t *generation);

/* Reports 1 when the token is the one the slot made in the given generation, else 0. */
int __mq_token_matches(uint64_t token, unsigned slot, uint32_t generation);

/* Copies the public attributes into the kernel's form. */
void __mq_attr_to_kernel(const struct mq_attr *attribute, struct kern_posix_mq_attr *kernel_attribute);

/* Copies the kernel's attributes into the public form. */
void __mq_attr_from_kernel(const struct kern_posix_mq_attr *kernel_attribute, struct mq_attr *attribute);

#endif
