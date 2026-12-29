/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the heap of vm/cell.h: where its cells are, what its
 * collector keeps, and the functions its files give one another.  The files of
 * that heap (vm/heap-*.c) include it, and vm/internal.h, for the heap begins the
 * engine's own structure; a program that has the older heap does not
 * (VM_HEAP_NEW, vm/vm.h).
 *
 * The heap has four kinds of places.  The young region is one range of
 * addresses: the nursery, where cells are made, and two halves for the ones a
 * copy found reached, of which one is in use.  The tenured cells are in
 * chunks, one after the other with the free pieces between them.  A large
 * cell is an allocation of its own.  The fixed cells are in blocks of one
 * size each, and a big one is by itself.
 *
 * A struct vm_heap of a program that has this heap begins with a struct
 * heap_space; the functions that C code calls are given the one and use the
 * other.  A heap is used by one thread at a time, so nothing here is locked.
 * Threads that take turns in it by a lock of their own (those that share the
 * atoms) hold that lock for every allocation, of a fixed cell or another: all
 * of them use the spare chunks, the remember set and the counts.
 */

#ifndef KEILAND_BROWSER_VM_HEAP_SPACE_H
#define KEILAND_BROWSER_VM_HEAP_SPACE_H

#include "vm/cell.h"

/* The smallest cell: a header. */
#define HEAP_CELL_MIN		16U

/* The smallest free piece on a list: a header and a link. */
#define HEAP_PIECE_MIN		24U

/* The bytes of a large cell that one mark stands for. */
#define HEAP_CARD		512U

/* The most a size from which cells are large may be: the last list of pieces begins there. */
#define HEAP_LARGE_MOST		32768U

/* A block of fixed cells, which begins at a multiple of its size. */
#define HEAP_FIXED_BLOCK	65536U

/* The largest fixed cell in a block; a larger one is allocated by itself. */
#define HEAP_FIXED_MOST		8192U

/* The sizes the fixed cells in blocks have. */
#define HEAP_FIXED_CLASSES	28U

/* The places the stack of the markings has from the start, and keeps after one; what it grows by past them goes back to the C library. */
#define HEAP_STACK_KEPT		((size_t)8192U)

/*
 * The lists of free pieces: one for each size up to 504 bytes (size / 8 is
 * its number; the first three are never used), then four for each power of
 * two, and the last from HEAP_LARGE_MOST on.
 */
#define HEAP_PIECE_EXACT	64U
#define HEAP_PIECE_LISTS	(HEAP_PIECE_EXACT + 25U)

/* Why a collection of the old cells is wanted: a chain of stale objects is long. */
#define HEAP_DUE_FOLLOW		0x1U

/* The heap is past the size it was to grow to. */
#define HEAP_DUE_SIZE		0x2U

/* Fixed cells that nothing reaches are kept, for the last collection was not to free them. */
#define HEAP_DUE_BODY		0x4U

/* A cell was refused where nothing may collect. */
#define HEAP_DUE_SHORT		0x8U

/* What there was no memory for after the old cells had been collected for it: a cell that is not large, and so none at all. */
#define HEAP_SHORT_SMALL	0x1U

/* A large one, beside which a small one may find a place. */
#define HEAP_SHORT_LARGE	0x2U

/* One of any size that the limit refused, whatever memory there is. */
#define HEAP_SHORT_LIMIT	0x4U

/* heap_tenure_take: for a cell a copy moves there, which may use the spare chunks and never fails. */
#define HEAP_TAKE_SPARE		0x1U

/* The bytes from the start of a large cell's record to the cell, which begins at a multiple of 8. */
#define HEAP_LARGE_BEGIN	((sizeof(struct heap_large) + 15U) & ~(size_t)15U)

/* The same for the record of a fixed cell that is too big for a block. */
#define HEAP_FIXED_LARGE_BEGIN	((sizeof(struct heap_fixed_large) + 15U) & ~(size_t)15U)

/*
 * What the slots of a new cell hold until its maker writes them, with
 * modes.poison: the value of a cell, at an address that no program of 64 bits
 * has.  A program of 32 bits reads the lower half, which may be one of its.
 */
#define HEAP_UNWRITTEN		0x0000DBDBDBDBDBD8ULL

/* What a walk of the collector does with the slots it is given. */
enum heap_phase {
	/* Copies the young cells, and writes their new addresses. */
	HEAP_PHASE_COPY,
	/* Marks what is reached. */
	HEAP_PHASE_MARK,
	/* Hands each slot to the visitor's check. */
	HEAP_PHASE_CHECK
};

/*
 * The sizes of a heap, in bytes.  A zero in what heap_space_create is given
 * takes the default.  graduate_bytes is one half.  A cell of large_bytes or
 * more is large; the tenure_age-th copy of a cell tenures it, so that with 1
 * no cell is copied twice.
 */
struct heap_config {
	size_t nursery_bytes;
	size_t graduate_bytes;
	size_t chunk_bytes;
	size_t large_bytes;
	/* The least use at which the old cells are collected. */
	size_t old_floor_bytes;
	/* The bytes of cells past which the heap asks for less, and an eighth above which it refuses: only a copy goes past that, once, by the young cells there are. */
	size_t limit_bytes;
	unsigned tenure_age;
};

/*
 * What the heap asks of its user, each with context.
 *
 * One that is NULL is not asked.  roots visits the roots that are in no table
 * of the heap.
 *
 * due says whether a collection is wanted at the next place that may free fixed
 * cells.  raise is 1 when due of the space has a reason, which may be said again
 * and again, and 0 when the last one is gone.  It comes from an allocation of any
 * kind, and from the end of a collection, which is not over yet: it does nothing
 * but note it.
 *
 * pressure drops caches, and reports whether it dropped any.  It comes from an
 * allocation, or right after a collection.  Nothing collects during it; it makes
 * no cell unless it has to, and has to do without, for a heap that is past its
 * limit makes none.
 *
 * may_release reports whether the next place where the engine looks
 * (heap_due_look) may free fixed cells, as far as the functions that run now
 * tell; without it the heap does not count on that.
 *
 * weak and weak_end are for cells that hold others weakly in a way of the
 * user's own.  They come from a collection of the old cells alone, in which the
 * program stands still from its beginning to its end.  weak comes when all
 * that was marked has been visited: it visits what is held for something that
 * is reached (heap_is_marked), and reports whether any of that was not
 * reached before; as long as it says so, what it marked is visited and it is
 * asked again.  weak_end comes once, after the last of them and before any cell
 * is finalized or freed: it drops what was not reached and visits the slots of
 * the rest, which marks nothing and gives them the objects in use.  Neither
 * makes a cell or runs a script.  A copy comes to neither: what may move is
 * visited in it as if it were held.
 */
struct heap_hooks {
	void *context;
	void (*roots)(struct vm_visitor *visitor, void *context);
	void (*due)(void *context, int raise);
	int (*pressure)(void *context);
	int (*may_release)(void *context);
	int (*weak)(struct vm_visitor *visitor, void *context);
	void (*weak_end)(struct vm_visitor *visitor, void *context);
};

/*
 * The modes that look for errors, all 0 in ordinary use; the environment asks
 * for them (heap_modes_read).
 */
struct heap_modes {
	/* Copies at every allocation of this many that may collect, whatever the ages of the cells. */
	unsigned move;
	/* Checks the heap around each collection: 1 ends the program at an error, 2 reports it and goes on. */
	unsigned verify;
	/* Frees the fixed cells at every place of this many that may, and keeps them poisoned for a while. */
	unsigned bodies;
	/* The request for memory that fails, counted from 1; one that never comes makes every allocation count its requests. */
	uint64_t fail;
	/* Fills what is freed, moved or not written yet. */
	unsigned poison;
};

/*
 * A free place among the tenured cells: a header whose type is NULL, and the
 * next piece of its list.  A place of 16 bytes has the header alone and is on
 * no list.
 */
struct heap_piece {
	struct vm_cell cell;
	struct heap_piece *next;
};

/*
 * A piece of the tenured region: this record, and the cells one after the
 * other up to its end, free places included.
 *
 * live is the bytes in it in use, as a sweep counts them for
 * heap_chunks_trim; at any other time it says the whole chunk, for a chunk no
 * sweep has just looked at is not to be taken for an empty one.
 */
struct heap_chunk {
	struct heap_chunk *next;
	struct heap_chunk *previous;
	/* The size of the chunk, the record included. */
	size_t bytes;
	size_t live;
	uint64_t reserved[4];
};

/*
 * A large cell: this record, the cell (HEAP_LARGE_BEGIN from here), and one
 * mark for every HEAP_CARD bytes of the cell, which says that a young cell
 * may be referred to from them.
 */
struct heap_large {
	struct heap_large *next;
	struct heap_large *previous;
	unsigned char *marks;
	size_t mark_count;
	/* The size of the allocation: the record, the cell and the marks. */
	size_t bytes;
	uint64_t reserved;
};

/*
 * A block of fixed cells of one size (HEAP_FIXED_BLOCK bytes).
 */
struct heap_block {
	struct heap_block *next;
	struct heap_block *previous;
	/* The other blocks of its size that have a cell and a free place, when it is one of them. */
	struct heap_block *free_next;
	struct heap_block *free_previous;
	uint32_t cell_bytes;
	uint32_t count;
	uint32_t used;
	/* Where the cells begin. */
	uint32_t first;
	/* The first free cell; they are linked by index plus 1 in the size of their headers. */
	uint32_t free_head;
	uint32_t reserved;
};

/*
 * The record before a fixed cell that is too big for a block.
 */
struct heap_fixed_large {
	struct heap_fixed_large *next;
	struct heap_fixed_large *previous;
	size_t bytes;
	uint64_t reserved;
};

/* A list of addresses, which doubles its memory as it grows; an empty one may have none. */
struct heap_list {
	void **items;
	size_t count;
	size_t capacity;
};

/*
 * A walk of the collector over slots.
 */
struct vm_visitor {
	struct vm_heap *heap;
	/* The cell that is visited, for an owned body its object; NULL for a root. */
	struct vm_cell *owner;
	enum heap_phase phase;
	/* While copying: a slot visited since this was cleared refers to a young cell. */
	int young;
	/* HEAP_PHASE_CHECK: given each slot, or each fixed cell, with context. */
	void (*check)(struct vm_visitor *visitor, const vm_value *slot, const void *fixed);
	void *context;
	/* HEAP_PHASE_CHECK: what kind of roots is visited, for a report, and the flags of a function of vm_root_add (VM_ROOT_). */
	const char *root;
	unsigned root_flags;
};

/* What the collections did, for the statistics and the tests. */
struct heap_counts {
	/* The copies heap_collect was asked for and made, and its collections of the old cells, which begin with a copy unless one was just made. */
	uint64_t copies;
	uint64_t olds;
	/* How often the heap was told of the end of a callback where it may collect, whether it copied anything then or not. */
	uint64_t callbacks;
	/* The copies that found too little memory to begin, and the allocations that failed for want of it. */
	uint64_t copies_refused;
	uint64_t cells_refused;
	/* The chunks a copy asked the system for after the last spare one: any at all says that too few were reckoned for it, which is an error of the heap. */
	uint64_t spare_late;
	/* How long all of either took, and the longest of each since the user last set that to 0, in nanoseconds. */
	uint64_t copy_time;
	uint64_t old_time;
	uint64_t copy_most;
	uint64_t old_most;
	uint64_t copied_bytes;
	uint64_t promoted_bytes;
	uint64_t freed_fixed;
	uint64_t follows;
	/* The fixed cells nothing reaches that the last collection of the old cells kept, their bytes with those outside the heap, and the most there were of these. */
	size_t held_count;
	size_t held_bytes;
	size_t held_most;
	size_t finalized;
	/* How often a collection asked the hook weak, together, and the most nanoseconds that one of them took for all that is held weakly. */
	uint64_t weak_asked;
	uint64_t weak_most;
	/* What the checks of modes.verify found, and those for which there was no memory. */
	size_t faults;
	size_t unchecked;
};

/* Finds the values that wait for a key, while a collection works through the ephemerons (vm/heap-weak.c). */
struct heap_index;

/*
 * A heap.
 */
struct heap_space {
	/* What the inline functions of vm/cell.h read; it must stay first. */
	struct vm_heap_head head;
	struct heap_config config;
	struct heap_hooks hooks;
	struct heap_modes modes;
	struct heap_counts counts;

	/* The young region: the nursery, then the two halves. */
	unsigned char *young;
	size_t young_bytes;
	/* The end of the nursery, whatever head.nursery_end says. */
	unsigned char *nursery_limit;
	unsigned char *graduate[2];
	/* Which half is in use, and the end of the cells in it. */
	unsigned graduate_used;
	unsigned char *graduate_end;
	/* While copying: the free part of the other half, and the first cell there not visited yet; to_next is NULL at any other time. */
	unsigned char *to_next;
	unsigned char *to_end;
	unsigned char *to_scan;
	/* While copying: a cell is tenured only when it does not fit the half, whatever its age. */
	int to_stay;
	/* The cells made outside the nursery since the last copy; the nursery tells of its own. */
	size_t made_outside;
	/* The young cells were copied for the collection of the old ones that follows at once: it does not do it again. */
	int just_copied;
	/* While copying: the old places of the cells that were tenured and are not visited yet. */
	struct vm_cell *promoted;

	/*
	 * The chunks of the tenured cells, and whole free ones that are a
	 * copy's as long as there is another place.  spare_wanted is how many
	 * the last copy asked for.
	 */
	struct heap_chunk *chunks;
	struct heap_chunk *spare;
	size_t spare_count;
	size_t spare_wanted;
	/* What copied_bytes and promoted_bytes together come to at most by the end of the copy for which the spare chunks were last reckoned. */
	uint64_t copy_most;
	/* The free pieces, and a bit for each list that has one. */
	struct heap_piece *pieces[HEAP_PIECE_LISTS];
	uint64_t piece_bits[2];
	struct heap_large *larges;

	/* The fixed cells. */
	struct heap_block *blocks;
	/* By size: the blocks that have a cell and a free place, and one without a cell that is kept for the next. */
	struct heap_block *block_free[HEAP_FIXED_CLASSES];
	struct heap_block *block_empty[HEAP_FIXED_CLASSES];
	struct heap_fixed_large *fixed_larges;
	/* The freed cells that are kept poisoned (modes.bodies). */
	struct heap_list quarantine;

	/* The bytes in use, headers and records included, and those outside the heap that it keeps. */
	size_t tenure_used;
	size_t large_used;
	size_t fixed_used;
	size_t external_used;
	/* The use at which the old cells are collected next, and what it was when that was set. */
	size_t soft;
	uint64_t soft_from;
	/* The bytes of cells at which the limit is looked at next. */
	size_t limit_next;

	/* The roots: the slots of vm_pin_global, the functions of vm_root_add, and the most pins there were. */
	struct heap_list globals;
	struct wb_vector roots;
	size_t pin_peak;

	/* The remember set, and the one a copy works through; the two change places. */
	struct heap_list remembered;
	struct heap_list remembered_before;
	/* A cell could not be listed: the next copy visits every cell that is not young. */
	int remember_all;

	/* The visitor of the walk that runs, for a function that is given the heap alone; NULL while none does. */
	struct vm_visitor *visitor;

	/* The tables with ephemerons this collection has reached. */
	struct vm_cell *weak_tables;
	/* The weak slots (struct vm_weak): the first weak_young of them refer to young cells, and no other does. */
	struct heap_list weaks;
	size_t weak_young;
	/* The owned bodies whose object is young, and the places promised for more (vm_native_room). */
	struct heap_list owned;
	size_t owned_room;
	/* The bodies every copy visits. */
	struct heap_list always;

	/* While marking: the marked cells that are not visited yet, and whether one found no room there. */
	struct heap_list stack;
	int stack_overflowed;
	/* While a collection works through the ephemerons: those that wait for their key, or NULL. */
	struct heap_index *index;

	/* Why a collection is wanted (HEAP_DUE_). */
	unsigned due;
	/* The stretches of code in which nothing may collect. */
	unsigned no_gc;
	/* While the heap is lent to another thread, an allocation never collects. */
	unsigned lent;
	/* How often the nursery was closed and not opened again (vm_nursery_close). */
	unsigned closed;
	int collecting;
	/* The allocations since the last copy modes.move asked for, and the places since modes.bodies last asked for a collection. */
	unsigned move_count;
	unsigned place_count;

	/*
	 * The bytes of the young cells that a collection of the old ones
	 * marked, when the copy at its beginning did not begin; the next copy
	 * reckons with them.  They are so only until the program goes on, and
	 * young_counted is 0 whenever it runs; young_live means nothing then.
	 */
	size_t young_live;
	int young_counted;
	/* The bytes still to be made elsewhere before another copy is tried, after one that did not begin. */
	size_t copy_wait;
	/*
	 * For which cells collecting the old ones for want of memory did not
	 * help (HEAP_SHORT_), and the bytes made since, and asked for in vain,
	 * which count for the small cells alone: until they are a fair part of
	 * the heap it is not done again for these.  The others have one more,
	 * whenever they ask for it (short_again), after each that was due.
	 * Who learns that there is memory again (hooks.pressure) sets the
	 * first to 0; a collection does so only when it made a fair part of
	 * the heap free, and clears the bit of the small cells alone when it
	 * emptied the nursery.
	 */
	unsigned short_of;
	uint64_t short_since;
	uint64_t short_asked;
	int short_again;
	/* When the last collection of the old cells ended, later by what the checks have taken since, and how long it took, in nanoseconds: large cells may ask for another by them. */
	uint64_t old_ended;
	uint64_t old_took;
	/* When non-NULL and nonzero, a task's deadline moved forward by what verification checks take. */
	uint64_t *verify_deadline;
	/* Bytes of non-young cells kept alive only through unreached fixed cells during the last uncovered old collection, and 1 while marking that stage. */
	size_t held_reached;
	int holding;
	/* The requests for memory so far, of which modes.fail names one. */
	uint64_t allocations;
};

/* The cells after a record begin at a multiple of 8, whatever the size of an address. */
_Static_assert(sizeof(struct heap_chunk) % 8U == 0U, "the first cell of a chunk begins at a multiple of 8");
_Static_assert(HEAP_LARGE_BEGIN % 8U == 0U, "a large cell begins at a multiple of 8");
_Static_assert(HEAP_FIXED_LARGE_BEGIN % 8U == 0U, "a big fixed cell begins at a multiple of 8");
_Static_assert(HEAP_LARGE_MOST == 1U << 15 && HEAP_PIECE_EXACT * 8U == 1U << 9, "four lists for each power of two between the two");
_Static_assert(HEAP_PIECE_LISTS <= 128U, "a bit for each list of pieces");
_Static_assert(sizeof(struct heap_piece) <= HEAP_PIECE_MIN, "the smallest piece on a list holds its link");
_Static_assert(sizeof(void *) != 8U || sizeof(struct heap_piece) == 24U, "a piece is a header and a link");
_Static_assert(sizeof(void *) != 8U || sizeof(struct heap_large) % 16U == 0U, "a large cell follows its record");

/* vm/heap-space.c */
int heap_space_create(struct heap_space *space, const struct heap_config *config, const struct heap_hooks *hooks);
void heap_space_destroy(struct heap_space *space);
void heap_modes_read(struct heap_modes *modes, struct heap_config *config);
void heap_due_raise(struct heap_space *space, unsigned reason);
void heap_due_clear(struct heap_space *space, unsigned reasons);
int heap_due_look(const struct heap_space *space, int release);
void heap_place_count(struct heap_space *space);
void heap_collect(struct heap_space *space, int old, int release);
void heap_turn_end(struct heap_space *space, int release, int64_t wait_us);

/* The end of a callback: the young cells, and the old ones when that is due. */
void heap_callback_end(struct heap_space *space, int release);
void heap_young_collect(struct heap_space *space);
void heap_soft_set(struct heap_space *space);
int heap_held_worth(const struct heap_space *space);
void heap_size_look(struct heap_space *space);
int heap_limit_allows(const struct heap_space *space, size_t bytes);
void heap_short_raise(struct heap_space *space);
int heap_is_forbidden(void);

/*
 * vm/heap-region.c, where nothing collects.
 *
 * With modes.poison a free place among the tenured cells is poisoned but for
 * its struct heap_piece, by the sweep that finds it and where a chunk is put
 * in use.  heap_piece_give unpoisons the one it is about to write, for the rest
 * of a place that was taken begins within the poisoned part; who takes a place
 * unpoisons all of it.  Memory that goes back to the system is not poisoned:
 * its addresses may be somebody else's next.
 */
int heap_fail_now(struct heap_space *space);
void *heap_memory_take(struct heap_space *space, size_t bytes);
int heap_region_create(struct heap_space *space);
void heap_region_destroy(struct heap_space *space);
void *heap_tenure_take(struct heap_space *space, size_t bytes, unsigned flags);
void heap_piece_give(struct heap_space *space, unsigned char *first, size_t bytes);
void heap_pieces_reset(struct heap_space *space);
int heap_spare_fill(struct heap_space *space, int *stay);
int heap_spare_give(struct heap_space *space);
void heap_chunks_trim(struct heap_space *space);
void *heap_large_take(struct heap_space *space, size_t bytes);
void heap_large_give(struct heap_space *space, struct heap_large *large);
struct heap_large *heap_large_of(struct vm_cell *cell);

/* vm/heap-fixed.c, where nothing collects. */
void *heap_fixed_take(struct heap_space *space, size_t bytes);
void heap_fixed_give(struct heap_space *space, struct vm_cell *cell);
void heap_fixed_each(struct heap_space *space, void (*each)(struct heap_space *space, struct vm_cell *cell, void *context), void *context);
size_t heap_fixed_size(unsigned class);
void heap_quarantine_turn(struct heap_space *space);
void heap_fixed_destroy(struct heap_space *space);
size_t heap_kept_bytes(const struct heap_space *space);
int heap_kept_give(struct heap_space *space, size_t bytes);

/* vm/heap-native.c */
void heap_native_visit(struct vm_visitor *visitor, struct vm_native *native);
void heap_native_finalize(struct heap_space *space, struct vm_native *native);
void heap_native_settle(struct heap_space *space, int copied);

/* vm/heap-root.c */
int heap_root_create(struct heap_space *space);
void heap_root_destroy(struct heap_space *space);
void heap_roots_visit(struct vm_visitor *visitor);
void heap_remember_cell(struct heap_space *space, struct vm_cell *cell);
int heap_list_push(struct heap_space *space, struct heap_list *list, void *item);
int heap_list_room(struct heap_space *space, struct heap_list *list, size_t more);
int heap_list_need(struct heap_space *space, struct heap_list *list, size_t more);
void heap_list_release(struct heap_list *list);
void heap_make_stale(struct heap_space *space, struct vm_cell *old, struct vm_cell *made);

/*
 * vm/heap-copy.c.  heap_copy leaves the nursery empty (head.nursery_next at
 * its start), or reports ENOMEM and has moved nothing.  heap_copy_value is
 * given a slot whose value is a young cell; a slot that may have any value
 * goes through vm_visit_value.
 *
 * It begins with heap_spare_fill, and with stay, or in the mode of moving, it
 * puts every cell in the other half, whatever its age, as long as the cell
 * fits there, and tenures the others; it takes no chunk of its own at the end.
 *
 * Of a stale object that is not young it visits what replaced it and what it
 * still answers for alone, a large one's too, whose marks tell of slots
 * nothing reads any more.  Of another large cell with parts it visits those
 * with a mark.
 *
 * Once it is sure to begin, and before it visits anything, it takes
 * remember_all into a variable of its own and clears it: a cell that is
 * remembered again during the copy is listed only while it is clear, and
 * one that finds no place then sets it anew.  When it was set, the list is
 * dropped, and the copy walks the cells that are not young and visits those
 * with the REMEMBERED bit, before the roots and heap_copy_drain: later the
 * walk would come to the cells this copy tenured and remembered.
 *
 * heap_copy_drain visits what was moved and not visited yet, and reports
 * whether there was anything.  With it heap_weak_copied brings along what the
 * ephemerons hold, and nothing is left to visit when it returns.
 *
 * heap_copy_find answers, while heap_copy runs and at no other time, whether
 * the cell of a value was reached so far, and where it is now.  Whoever has a
 * slot that is weak asks it in a copy, and looks at nothing of the young cell
 * itself: one that was not moved may be a stale object whose newer was.  After
 * a marking whether a cell lives is told by the mark of its newest
 * (vm_cell_newest, heap_is_marked) instead, for a young one as for any other.
 */
int heap_copy(struct heap_space *space);
void heap_copy_value(struct vm_visitor *visitor, vm_value *slot);
int heap_copy_find(const struct heap_space *space, vm_value value, vm_value *now);
int heap_copy_drain(struct vm_visitor *visitor);

/*
 * vm/heap-old.c.  heap_mark_value is given a slot whose value is a cell.
 *
 * heap_old begins with heap_copy, unless its caller has just done so
 * (just_copied).  When that did not begin it marks the young cells where they
 * are, leaves remember_all as it is, and reports in young_live the bytes of all
 * that a copy right after it can reach among them, with young_counted;
 * otherwise young_counted stays 0.
 *
 * It asks for the ephemerons of all the tables that were reached after the
 * last other cell was visited (heap_weak_marked), and when it keeps fixed
 * cells that nothing reaches it asks again after those: the tables stay linked
 * until heap_weak_settle, which decides by the marks and comes before any cell
 * is freed.  Whenever nothing is left to visit after that, the user is asked
 * for what it holds weakly in its own way (hooks.weak), and then the tables
 * again if that was anything.
 *
 * heap_mark_value gives a slot that has a stale object the one in use, and
 * remembers the visitor's owner when that is not young and the other is.
 * heap_mark_drain visits what was marked and not visited yet, and what this
 * marks; nothing is left to visit when it returns.
 */
void heap_old(struct heap_space *space, int release);
void heap_mark_value(struct vm_visitor *visitor, vm_value *slot);
void heap_mark_fixed(struct vm_visitor *visitor, struct vm_cell *cell);
void heap_mark_drain(struct vm_visitor *visitor);

/*
 * vm/heap-weak.c.  A collection tells of each table it visits once
 * (heap_weak_reached), and asks for the ephemerons of all of them after the
 * last other cell was visited: a copy by heap_weak_copied, which also puts a
 * table that is not young and refers to a young cell in the remember set
 * again, and a marking by heap_weak_marked, again each time the user or the
 * fixed cells that are kept led to more, and then by heap_weak_settle.
 *
 * The tables that were reached are linked from weak_tables, which is empty
 * whenever no collection runs: heap_weak_copied leaves it so, and so does
 * heap_weak_settle.  While the first and heap_weak_marked work through them,
 * heap_copy_drain and heap_mark_drain tell of further tables, which are linked
 * before the others.
 *
 * Both of these drains set the visitor's owner to what they visit: it is set to
 * the table anew for each of its slots.
 *
 * index is there within heap_weak_copied, at most, or from a time within
 * heap_weak_marked up to heap_weak_settle: never for both.  While it is,
 * heap_index_reached is given every cell that is moved, by the address it had
 * before, or marked, one without slots included; it visits nothing.  A copy has
 * one place where a cell comes to count as reached, and so has a marking.
 *
 * A finalize takes weak slots off the list (vm_weak_remove) at the end of a
 * copy, after a marking and when the heap is destroyed: always after
 * heap_weak_copied or heap_weak_settle, and before the list is freed.
 */
void heap_weak_reached(struct heap_space *space, struct vm_cell *table);
void heap_weak_copied(struct vm_visitor *visitor);
void heap_weak_marked(struct vm_visitor *visitor);
void heap_weak_settle(struct heap_space *space);
void heap_index_reached(struct heap_space *space, const struct vm_cell *key);

/*
 * vm/heap-verify.c.  heap_verify is called where a collection begins or has
 * ended; marked says that it was one of the old cells, after which no slot has
 * a stale object.  It changes nothing in the heap but counts.faults,
 * counts.unchecked and pin_peak.  The time it takes is no time of the program's:
 * its caller moves old_ended on by it, so that the next collection comes at the
 * same allocation as without a check.
 */
void heap_verify(struct heap_space *space, const char *when, int marked);
void heap_poison(void *memory, size_t bytes);
void heap_unpoison(void *memory, size_t bytes);

/* Reports the space of a heap, which begins with it. */
static __inline struct heap_space *
heap_space_of(
	struct vm_heap *heap)
{
	/* The space begins the structure. */
	return (struct heap_space *)(void *)heap;
}

/* Reports the first cell of a chunk, or the free place there. */
static __inline struct vm_cell *
heap_chunk_first(
	struct heap_chunk *chunk)
{
	/* The cells follow the record. */
	return (struct vm_cell *)(void *)((unsigned char *)chunk + sizeof(struct heap_chunk));
}

/* Reports the cell of a large cell's record. */
static __inline struct vm_cell *
heap_large_cell(
	struct heap_large *large)
{
	/* The cell follows the record. */
	return (struct vm_cell *)(void *)((unsigned char *)large + HEAP_LARGE_BEGIN);
}

/*
 * Tells whether a cell has marks for its parts (struct heap_large).  A fixed
 * cell that is too big for a block is large too, and has none.
 */
static __inline int
heap_has_marks(
	const struct vm_cell *cell)
{
	/* Only a large cell that is not fixed does. */
	if ((cell->gc & (VM_GC_LARGE | VM_GC_FIXED)) == VM_GC_LARGE)
		return 1;

	/* It is not large, or fixed. */
	return 0;
}

/*
 * Tells whether the marking that runs, or ran last, reached a cell.
 *
 * After a marking of the young cells in their place it means nothing for a
 * young one that a slot of a reached cell does not lead to: one that was dead
 * at two markings has the color it was made with again.
 */
static __inline int
heap_is_marked(
	const struct heap_space *space,
	const struct vm_cell *cell)
{
	/* Its color is the heap's. */
	if (((cell->gc ^ space->head.color) & VM_GC_COLOR) == 0U)
		return 1;

	/* A cell that is never freed counts as reached. */
	if ((cell->gc & VM_GC_PERMANENT) != 0U)
		return 1;

	/* Nothing reached it. */
	return 0;
}

#endif
