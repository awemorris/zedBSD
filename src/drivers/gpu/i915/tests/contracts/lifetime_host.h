/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host's threaded stand-ins of the lifetime contract test: locks and
 * wait queues over pthreads, a page pool that remembers what was given
 * back, and an engine that walks the address space of the request it runs.
 */

#ifndef DRIVERS_GPU_I915_TESTS_CONTRACTS_LIFETIME_HOST_H
#define DRIVERS_GPU_I915_TESTS_CONTRACTS_LIFETIME_HOST_H

#include <pthread.h>
#include <stdint.h>

/* How many addresses the engine can be told to look up when a request starts. */
#define LIFETIME_WATCHES	4U

/* A call run on a thread of its own, and whether it slept or returned. */
struct lifetime_probe {
	/* What the thread calls, with what. */
	void (*run)(void *argument);
	void *argument;

	/* The thread. */
	pthread_t thread;

	/* How many times it went to sleep, and whether the call returned. */
	unsigned sleeps;
	int returned;
};

/* The page pool. */
void lifetime_pool_reset(void);
int lifetime_page_live(uint64_t address);
unsigned lifetime_page_returns(uint64_t address);
unsigned lifetime_page_resets_before_return(uint64_t address);
unsigned lifetime_pages_live(void);
uint64_t lifetime_last_large_run(void);
void lifetime_fail_table_page(unsigned nth);
void lifetime_memory_short(int short_of_memory);
void lifetime_memory_answer(int error);

/* The engine. */
void lifetime_engine_reset_state(void);
void lifetime_engine_watch(unsigned slot, uint64_t va);
void lifetime_engine_allow(unsigned count);
int lifetime_engine_wait_started(unsigned count);
int lifetime_engine_wait_awaited(unsigned count);
uint64_t lifetime_engine_saw(unsigned request, unsigned slot);
unsigned lifetime_engine_bad_writes(void);
void lifetime_engine_write_late(void);
void lifetime_engine_hang(void);
void lifetime_clock_advance(uint64_t milliseconds);
void lifetime_process_set(int process);
void lifetime_engine_fail_reset(int error);
void lifetime_engine_fail_submit(unsigned count);
void lifetime_engine_fail_status(unsigned count);
unsigned lifetime_engine_resets(void);

/* The log: how many lines since the watch began have a format with this part. */
void lifetime_log_watch(const char *part);
unsigned lifetime_log_hits(void);

/* The GT objects the worker's contexts take. */
unsigned lifetime_context_releases(void);
unsigned lifetime_vectors_freed(void);

/* The node's publication, which the serving thread reaches. */
int lifetime_wait_published(void);

/* The probes. */
void lifetime_probe_start(struct lifetime_probe *probe, void (*run)(void *), void *argument);
int lifetime_probe_settle(struct lifetime_probe *probe);
int lifetime_probe_returned(struct lifetime_probe *probe);
unsigned lifetime_probe_sleeps(struct lifetime_probe *probe);
void lifetime_probe_join(struct lifetime_probe *probe);

#endif
