/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU sessions of the process: how many are open, which sites are
 * refused one, and how much GPU memory they hold together.  The layers that
 * draw for a page share these numbers, for every session takes one of the
 * kernel's GPU handles, of which a driver has only a few.
 *
 * Any thread may call.  The calls lock among themselves and call nothing
 * else while they hold the lock.  Without the program's threads
 * (browser_threads_set) there is no lock and no session is given.
 */

#ifndef KEILAND_BROWSER_GPU_SESSION_H
#define KEILAND_BROWSER_GPU_SESSION_H

#include <stdint.h>

/* The most GPU sessions a process has open at once. */
#define GPU_SESSIONS		16U

/* One place among the process's sessions, as gpu_session_take gave it and gpu_session_give takes it back. */
struct gpu_session_place {
	uint32_t index;
};

/*
 * Takes a place for a session of a site, the origin's text.  Reports 0,
 * EPERM for a refused site, EBUSY when GPU_SESSIONS are taken, ENOTSUP
 * without the program's threads, or ENOMEM.  Every place taken is given back
 * exactly once, also after its device was lost.
 */
int gpu_session_take(const char *origin, struct gpu_session_place *place);
void gpu_session_give(const struct gpu_session_place *place);

/*
 * The sites whose work lost a session.  blame records it: after the first
 * loss the site is refused until forgive says its page was loaded again,
 * after the second for the rest of the process.  refused tells whether a
 * site is refused now (1) or not (0).
 */
void gpu_session_blame(const char *origin);
void gpu_session_forgive(const char *origin);
int gpu_session_refused(const char *origin);

/* Whether a site lost a session twice, and so is refused for the rest of the process (1), or not (0). */
int gpu_session_banned(const char *origin);

/*
 * The GPU memory the sessions hold together.  limit is told the bytes of a
 * device's largest heap: the most they may hold is a quarter of it, between
 * 256 MiB and 2 GiB, and the least of those told; before any was told it is
 * 256 MiB.  charge counts bytes before they are allocated and reports 0,
 * ENOMEM when they do not fit (nothing is counted), or what the lock
 * reported; credit gives back bytes charged.
 */
void gpu_memory_limit(uint64_t heap);
int gpu_memory_charge(uint64_t bytes);
void gpu_memory_credit(uint64_t bytes);

#endif
