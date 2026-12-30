/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The dedicated workers of a view (worker.c): each runs on a thread of its
 * own, with a heap of its own, and talks with its owner over a pair of
 * message ports of the view's registry (ports.h).
 */

#ifndef VIEW_WORKER_H
#define VIEW_WORKER_H

#include <stddef.h>
#include <stdint.h>

struct bind_tape;
struct bind_worker_calls;
struct browser_view;
struct page;
struct page_heap;
struct view_frames;
struct view_ports;
struct view_workers;
struct wb_mutex;

/* The calls of the windows of the view's threads, whose context is the view's workers (bind_window_set_worker). */
extern const struct bind_worker_calls view_worker_window_calls;

/*
 * Makes the workers of a view (none yet), which share the lock of the
 * frames' registry (lock), its message ports and its numbers of windows
 * (next_number); destroy ends what is left.
 */
int view_workers_create(struct view_frames *frames, struct wb_mutex *lock, struct view_ports *ports, uint64_t *next_number, struct view_workers **workers);
void view_workers_set_view(struct view_workers *workers, struct browser_view *view);
void view_workers_destroy(struct view_workers *workers);

/* Reaps the workers that ended (the view's agent held, no lock). */
void view_workers_round(struct view_workers *workers);

/* The view ends: end asks every worker to end and join waits for them and reaps them. */
void view_workers_end(struct view_workers *workers);
void view_workers_join(struct view_workers *workers);

/*
 * Tells whether every worker of a page (top: the number of its window) rests,
 * and with freeze puts them away when they do.
 */
int view_workers_rest(struct view_workers *workers, uint64_t top, int freeze);

/* Lets the workers of a page shown again go on, their clocks from where they stopped. */
void view_workers_thaw(struct view_workers *workers, uint64_t top);

/*
 * The registry's side (the frames' lock held): a message port end was cut
 * (cut), a message for an end at home in a worker's window (port: ENOENT for
 * no such worker, ENOBUFS for a full inbox when bounded), and whether a
 * worker has work left by a time on the monotonic clock (working, as
 * view_remotes_working).
 */
void view_workers_cut(struct view_workers *workers, uint64_t id);
int view_workers_port(struct view_workers *workers, uint64_t number, uint64_t id, int64_t seq, struct bind_tape *tape, int bounded);
int view_workers_working(struct view_workers *workers, uint64_t by_ns);

/*
 * Makes the page of a worker's window on its thread, in its heap: the view's
 * fonts, console, loader and instance, and nothing that draws (view.c).
 */
int view_make_worker_page(struct browser_view *view, const void *stack_base, struct page_heap *shared, struct page **page);

#endif
