/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CPU time of a thread, measured at the context switches.
 *
 * The CPU that switches a thread out adds the counts of the monotonic
 * counter the thread held it for.  The time of a thread that is running now
 * is the finished runs plus the run under way, so a thread on another CPU
 * can be read at any moment without asking that CPU.
 *
 * The header reads no kernel object and takes no lock, so that it can be
 * tested on its own.
 */

#ifndef KERN_KERN_CPU_TIME_H
#define KERN_KERN_CPU_TIME_H

#include <stdint.h>

/*
 * The time one thread has spent on a CPU, in counts of the monotonic counter.
 *
 * Only the CPU that switches the thread in or out writes it, and one
 * thread's switches never overlap.  A reader on any CPU takes no lock: the
 * sequence is odd while a write is under way and changes with each write.
 */
struct cpu_time {
	unsigned sequence;
	unsigned running;	/* 1 while the thread is on a CPU */
	uint64_t since;		/* the counter when it got the CPU */
	uint64_t counts;	/* the counts of its finished runs */
};

static __inline void cpu_time_start(struct cpu_time *time, uint64_t now);
static __inline void cpu_time_stop(struct cpu_time *time, uint64_t now);
static __inline uint64_t cpu_time_read(const struct cpu_time *time, uint64_t now);

/* Begins a run of the thread at the counter's value. */
static __inline void
cpu_time_start(
	struct cpu_time *time,
	uint64_t now)
{
	unsigned sequence;

	/* Makes the sequence odd, so that a reader of a half-written value retries. */
	sequence = __atomic_load_n(&time->sequence, __ATOMIC_RELAXED);
	__atomic_store_n(&time->sequence, sequence + 1U, __ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_RELEASE);

	/* Records when the run began; a 32-bit machine stores the value in two parts. */
	*(volatile uint64_t *)&time->since = now;
	*(volatile unsigned *)&time->running = 1U;

	/* Makes the sequence even: the fields are whole. */
	__atomic_store_n(&time->sequence, sequence + 2U, __ATOMIC_RELEASE);
}

/*
 * Ends the run at the counter's value and adds its counts.
 *
 * A thread with no run under way (one the kernel started before the first
 * switch) adds nothing, and nor does a counter that reads behind the start.
 */
static __inline void
cpu_time_stop(
	struct cpu_time *time,
	uint64_t now)
{
	uint64_t since;
	uint64_t counts;
	unsigned sequence;
	unsigned running;

	/* Makes the sequence odd, so that a reader of a half-written value retries. */
	sequence = __atomic_load_n(&time->sequence, __ATOMIC_RELAXED);
	__atomic_store_n(&time->sequence, sequence + 1U, __ATOMIC_RELAXED);
	__atomic_thread_fence(__ATOMIC_RELEASE);

	/* Adds the run under way to the finished ones. */
	running = *(volatile unsigned *)&time->running;
	since = *(volatile uint64_t *)&time->since;
	if (running != 0U && now > since) {
		counts = *(volatile uint64_t *)&time->counts;
		*(volatile uint64_t *)&time->counts = counts + (now - since);
	}

	/* The thread is off the CPU. */
	*(volatile unsigned *)&time->running = 0U;

	/* Makes the sequence even: the fields are whole. */
	__atomic_store_n(&time->sequence, sequence + 2U, __ATOMIC_RELEASE);
}

/*
 * Reports the counts the thread has spent on CPUs, the run under way up to
 * the counter's value included.
 */
static __inline uint64_t
cpu_time_read(
	const struct cpu_time *time,
	uint64_t now)
{
	uint64_t since;
	uint64_t counts;
	unsigned running;
	unsigned before;
	unsigned after;

	/* Copies the fields until no write came between the two readings of the sequence. */
	for (;;) {
		before = __atomic_load_n(&time->sequence, __ATOMIC_ACQUIRE);
		if ((before & 1U) != 0U)
			continue;

		running = *(const volatile unsigned *)&time->running;
		since = *(const volatile uint64_t *)&time->since;
		counts = *(const volatile uint64_t *)&time->counts;

		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		after = __atomic_load_n(&time->sequence, __ATOMIC_RELAXED);
		if (before == after)
			break;
	}

	/* A run under way counts too, unless the counter reads behind its start. */
	if (running != 0U && now > since)
		return counts + (now - since);

	/* Reports the finished runs. */
	return counts;
}

#endif
