/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CSS module's way to the heap's atoms: the lock that keeps them one thread's at a time while lanes on several
 * threads share an engine (css/internal.h).
 */

#include "css/internal.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"
#include "vm/vm.h"

#include <assert.h>
#include <stdint.h>

/*
 * The lock of the heap's atoms and strings, the one lock all engines share because the heap is the process's.  It is made
 * the first time css_atom_concurrent_begin takes it and lives as long as the process; it is held only inside the calls
 * below and around a URL resolver, and never together with an engine's lock.
 */
static struct wb_static_mutex css_atom_mutex = WB_STATIC_MUTEX_INIT;

/*
 * How many engines are shared among lanes at the moment: while it is not 0 the atoms are taken under the lock.  It is read
 * and written with atomic operations, and written only by the thread that begins or ends the sharing of an engine.
 */
static int css_atom_sharing;

/* How many times the lock was taken, from the start of the process: it is counted only when it was taken, for css_atom_locks. */
static uint64_t css_atom_taken;

/* Whether the calling thread holds the lock (css_atom_enter). */
static PORTABLE_THREAD_LOCAL int css_atom_mine;

static int css_atom_held(void);

/*
 * Counts one more shared engine, after making sure the lock can be taken.
 * The heap checks from now on that who makes an atom in it, or a string
 * that is never moved, holds the lock; it does not look at other cells.
 */
int
css_atom_concurrent_begin(
	struct vm_heap *heap)
{
	int error;

	/* The lock is made by its first take; one that cannot be made leaves nothing shared. */
	error = wb_static_mutex_lock(&css_atom_mutex);
	if (error != 0)
		return error;
	wb_static_mutex_unlock(&css_atom_mutex);

	/* From now on the calls below take the lock. */
	portable_atomic_fetch_add(&css_atom_sharing, 1, PORTABLE_ACQ_REL);
	vm_heap_share_strings(heap, css_atom_held);

	/* Succeeded: the atoms are shared. */
	return 0;
}

/*
 * Counts one fewer shared engine.
 */
void
css_atom_concurrent_end(
	struct vm_heap *heap)
{
	/* The engine no longer needs the lock. */
	vm_heap_share_strings(heap, NULL);
	portable_atomic_fetch_sub(&css_atom_sharing, 1, PORTABLE_ACQ_REL);
}

/*
 * Takes the lock of the atoms when an engine is shared, and tells whether it did.
 */
int
css_atom_enter(void)
{
	int sharing;
	int error;

	/* The decision is made once, so that css_atom_leave gives back what was taken however the count moves meanwhile. */
	sharing = portable_atomic_load(&css_atom_sharing, PORTABLE_ACQUIRE);
	if (sharing == 0)
		return 0;

	/* The lock was made by css_atom_concurrent_begin, so taking it cannot fail. */
	error = wb_static_mutex_lock(&css_atom_mutex);
	assert(error == 0);
	(void)error;

	/* Counts the take for css_atom_locks. */
	portable_atomic_fetch_add(&css_atom_taken, 1U, PORTABLE_RELAXED);

	/* The lock is held. */
	css_atom_mine = 1;
	return 1;
}

/*
 * Gives back the lock css_atom_enter took (locked is what it returned).
 */
void
css_atom_leave(
	int locked)
{
	/* Nothing was taken. */
	if (locked == 0)
		return;

	/* The next thread's turn. */
	css_atom_mine = 0;
	wb_static_mutex_unlock(&css_atom_mutex);
}

/*
 * Tells how many times the lock of the atoms was taken.
 */
uint64_t
css_atom_locks(void)
{
	uint64_t taken;

	/* The count may be moving. */
	taken = portable_atomic_load(&css_atom_taken, PORTABLE_RELAXED);
	return taken;
}

/*
 * Makes the atom of some UTF-16 units, or finds the one made before.
 */
struct vm_string *
css_atom_from_units(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length)
{
	struct vm_string *atom;
	int locked;

	/* The heap's table of atoms grows, so a shared engine's lanes take turns. */
	locked = css_atom_enter();

	atom = vm_atom_from_units(heap, units, length);

	css_atom_leave(locked);

	/* The atom (NULL for no memory). */
	return atom;
}

/*
 * Finds the atom of some UTF-16 units, or NULL when there is none.
 */
struct vm_string *
css_atom_find_units(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length)
{
	struct vm_string *atom;
	int locked;

	/* A lookup must not run while another lane makes an atom, for the table moves when it grows. */
	locked = css_atom_enter();

	atom = vm_atom_find_units(heap, units, length);

	css_atom_leave(locked);

	/* The atom, or NULL. */
	return atom;
}

/*
 * Makes the atom of an ASCII string, or finds the one made before.
 */
struct vm_string *
css_atom_from_ascii(
	struct vm_heap *heap,
	const char *ascii)
{
	struct vm_string *atom;
	int locked;

	/* The same table, the same turns. */
	locked = css_atom_enter();

	atom = vm_atom_from_ascii(heap, ascii);

	css_atom_leave(locked);

	/* The atom (NULL for no memory). */
	return atom;
}

/* Tells whether the calling thread holds the lock, for the heap's check (vm_heap_share_strings). */
static int
css_atom_held(void)
{
	/* The thread's own mark, which no other one writes. */
	return css_atom_mine;
}
