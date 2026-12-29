/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shared host test stubs for userfs kernel subsystems.
 *
 * Provides pthread-backed locks and wait queues with spinlock-irqsave and
 * unlocked-signal-check validation, a manually-advanced millisecond clock,
 * copyin/copyout fault and hook injection, allocator tracking and OOM
 * injection, file descriptor and reference tracking, and HAL_FATAL capture.
 */

#ifndef TESTS_USERFS_HOST_STUBS_H
#define TESTS_USERFS_HOST_STUBS_H

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>

#include <kern/cdev.h>
#include <kern/cred.h>
#include <kern/file.h>
#include <kern/lock.h>
#include <kern/mount.h>
#include <kern/process.h>
#include <kern/signal.h>
#include <kern/thread.h>
#include <kern/waitq.h>

typedef void (*userfs_stub_copy_hook_t)(
	void *context,
	const void *kernel_addr,
	uintptr_t user_addr,
	size_t size);

void userfs_stub_reset_all(void);

/* Thread and process binding. */
void userfs_stub_bind_thread(struct thread *thread, struct process *process);
void userfs_stub_init_process(struct process *process, pid_t pid, uint64_t generation);
void userfs_stub_init_thread(struct thread *thread, struct process *process);
void userfs_stub_set_cred(struct thread *thread, struct ucred *cred);
void userfs_stub_set_signal_fatal(struct thread *thread, enum signal_fatal fatal);
void userfs_stub_set_signal_terminating(struct thread *thread, int pending);
void userfs_stub_set_signal_unblocked(struct thread *thread, int pending);

/* Manually-advanced monotonic clock in milliseconds/ticks. */
void userfs_stub_clock_set(uint64_t ms);
void userfs_stub_clock_advance(uint64_t delta_ms);
uint64_t userfs_stub_clock_get(void);
void userfs_stub_realtime_set(int64_t sec, long nsec);

/* copyin/copyout fault and mid-copy hook injection. */
void userfs_stub_fail_copyin(unsigned nth_call, int error);
void userfs_stub_fail_copyout(unsigned nth_call, int error);
void userfs_stub_set_copyout_hook(userfs_stub_copy_hook_t hook, void *context, size_t min_size);
void userfs_stub_clear_copy_controls(void);

/* Allocator tracking and OOM injection. */
void userfs_stub_fail_alloc_on(unsigned nth_call);
unsigned userfs_stub_alloc_call_count(void);
unsigned userfs_stub_live_allocs(void);

/* File and descriptor table helpers. */
struct file *userfs_stub_alloc_file(int flags);
void userfs_stub_free_file(struct file *file);
int userfs_stub_bind_fd(struct process *process, int fd, struct file *file);
void userfs_stub_unbind_fd(struct process *process, int fd);
unsigned userfs_stub_live_file_refs(void);

/* Namespace gate and HAL_FATAL capture. */
void userfs_stub_set_gate_owned(int owned);
void userfs_stub_fatal_jmp_begin(jmp_buf *env);
void userfs_stub_fatal_jmp_end(void);
unsigned userfs_stub_fatal_count(void);

/* Lock and poll diagnostics. */
unsigned userfs_stub_signal_check_while_locked_count(void);
unsigned userfs_stub_waiters_count(void);
unsigned userfs_stub_poll_notify_count(const void *object);
uint64_t userfs_stub_poll_notify_seq(void);
void userfs_stub_wait_poll_notify(uint64_t seen_seq);
const struct filesystem_type *userfs_stub_registered_fs(void);
const struct cdev_ops *userfs_stub_registered_cdev(const char **name_out, dev_t *rdev_out);

/* Host thread, barrier and diagnostic helpers for freestanding kernel host tests. */
int userfs_stub_thread_create(void **handle_out, void *(*fn)(void *), void *arg);
void userfs_stub_thread_join(void *handle);
void userfs_stub_barrier_init(void **handle_out, unsigned count);
void userfs_stub_barrier_wait(void *handle);
void userfs_stub_barrier_destroy(void *handle);
void userfs_stub_sleep_ms(unsigned milliseconds);
void userfs_stub_printf(const char *fmt, ...);
void userfs_stub_abort(void);

#endif
