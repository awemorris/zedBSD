/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * ISO C and commonly used BSD stdlib interfaces.
 */

#include "src/libc/heap.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
extern pid_t waitpid(pid_t, int *, int);

/*
 * How many handlers a list holds before it first needs the heap.
 *
 * C and POSIX require room for at least 32 atexit() registrations and allow
 * more; a list has no upper bound, but its first block is static so that a
 * small program, or one that registers before its heap is usable, never
 * allocates for its handlers.
 */
#define EXIT_HANDLER_FIRST_BLOCK 64

/*
 * An exit handler is either a plain atexit function or the C++ ABI's form,
 * which takes an argument.  Both run in the reverse of their registration
 * order, in one sequence, because C++ requires a static object to be
 * destroyed before anything registered before it.  Each names the object
 * it belongs to -- the ELF header address of the shared object or program,
 * which is the __dso_handle the linker defines in each of them -- so that
 * dlclose() can run an object's handlers before its code goes away.
 */
struct exit_handler {
	void (*plain)(void);
	void (*with_argument)(void *);
	void *argument;
	void *owner;
};

/*
 * One list of handlers, oldest first, that grows without a limit.
 *
 * It starts in its static first block.  When a registration finds it full,
 * the entries move to a heap block twice the size, and each later doubling
 * frees the heap block it leaves.  A list never shrinks, so the room left
 * by handlers already run is reused.  The handler lock protects every
 * field.
 */
struct exit_handler_list {
	struct exit_handler *entries;
	size_t count;
	size_t capacity;
	struct exit_handler *first_block;
};

/*
 * What one call of system() has to undo: the shell it started and the
 * signal mask its thread had.  It lives on the caller's stack, where the
 * cancellation handler finds it.
 */
struct system_call_state {
	pid_t child;
	sigset_t mask;
};

/*
 * The first blocks of the two lists.
 *
 * They are the lists' storage until the first doubling, and stay unused
 * afterwards; they are never freed.
 */
static struct exit_handler exit_handler_block[EXIT_HANDLER_FIRST_BLOCK];
static struct exit_handler quick_handler_block[EXIT_HANDLER_FIRST_BLOCK];

/*
 * The handlers exit() runs: atexit() and __cxa_atexit() registrations not
 * yet run, which __cxa_finalize() also runs early for one object.
 */
static struct exit_handler_list exit_handlers = {
	exit_handler_block,
	0,
	EXIT_HANDLER_FIRST_BLOCK,
	exit_handler_block
};

/*
 * The handlers quick_exit() runs: at_quick_exit() registrations, all of
 * the plain form and owned by no object.
 */
static struct exit_handler_list quick_handlers = {
	quick_handler_block,
	0,
	EXIT_HANDLER_FIRST_BLOCK,
	quick_handler_block
};

/*
 * The lock over both handler lists.
 *
 * It is held only to change a list, never while a handler runs or while
 * memory is allocated or freed, so a handler may register or finalize
 * others.  Zero means nobody holds it.
 */
static volatile uint32_t handler_lock;

/*
 * The lock over the three variables of system() below, and the function
 * fork() calls in the child to put them right (pthread.c).  The lock is held
 * while the count and the actions of SIGINT and SIGQUIT change, and by
 * fork().
 */
extern void __libc_system_lock(void);
extern void __libc_system_unlock(void);
extern void (*__libc_system_fork_child)(void);

/*
 * How many calls of system() are running a command.  SIGINT and SIGQUIT are
 * ignored while it is not zero: the first call ignores them and the last one
 * puts them back.
 */
static unsigned system_running;

/*
 * The actions SIGINT and SIGQUIT had before the first running system()
 * ignored them.  They are written only while the count is zero, so a call
 * that is counted may read them without the lock.
 */
static struct sigaction system_interrupt;
static struct sigaction system_quit;

static void *exit_handler_owner(const void *address);
static int exit_handler_add(struct exit_handler_list *list, const struct exit_handler *handler);
static int exit_handler_take(struct exit_handler_list *list, void *owner, struct exit_handler *handler);
static void exit_handler_run(const struct exit_handler *handler);
static void system_signals_enter(sigset_t *mask);
static void system_signals_leave(const sigset_t *mask);
static void system_cancelled(void *state);
static void system_fork_child(void);
static void system_restore_ignored(int signo, const struct sigaction *saved);

/*
 * The thread that runs exit(), named by the address of its errno, or 0 while
 * none does.
 *
 * It is set once and stays set, because exit() does not return.  A child of
 * fork() starts with none: the thread it names may not be in the child.
 */
static volatile uintptr_t exit_owner;

void __libc_exit_enter(void);

static void lock_handlers(void)
{ while (__atomic_exchange_n(&handler_lock, 1U, __ATOMIC_ACQUIRE) != 0) ; }
static void unlock_handlers(void)
{ __atomic_store_n(&handler_lock, 0U, __ATOMIC_RELEASE); }

/*
 * Registers a function to run at exit.
 *
 * The function belongs to the object its code lies in, so unloading that
 * object runs it then, through __cxa_finalize(), and nothing calls it after
 * its code is unmapped.  The object is found from the function's address,
 * not from the caller's return address, which a caller's tail call to
 * atexit() would leave pointing at the caller's own caller.
 */
int
atexit(
	void (*fn)(void))
{
	struct exit_handler handler;
	int error;

	/* Rejects a registration with nothing to run. */
	if (fn == NULL)
		return -1;

	/* Describes the plain form, owned by the function's object. */
	handler.plain = fn;
	handler.with_argument = NULL;
	handler.argument = NULL;
	handler.owner = exit_handler_owner((const void *)fn);

	/* Records it after every earlier registration. */
	error = exit_handler_add(&exit_handlers, &handler);

	/* Reports that there was no memory to record it. */
	if (error != 0)
		return -1;

	/* Succeeded: exit() or the object's unloading will run it. */
	return 0;
}

/*
 * Registers a static object's destructor.
 *
 * The Itanium C++ ABI's registration: the destructor takes the object, and
 * the handle is the __dso_handle of the shared object it lives in, so that
 * unloading that object runs it early, through __cxa_finalize().  A caller
 * that gives no handle gets the object of the destructor's code, as for
 * atexit().
 */
int
__cxa_atexit(
	void (*destructor)(void *),
	void *object,
	void *handle)
{
	struct exit_handler handler;
	int error;

	/* Rejects a registration with nothing to run. */
	if (destructor == NULL)
		return -1;

	/* Describes the form with an argument, owned by the handle's object. */
	handler.plain = NULL;
	handler.with_argument = destructor;
	handler.argument = object;
	handler.owner = handle;

	/* Without a handle, the object the destructor's code lies in owns it. */
	if (handle == NULL)
		handler.owner = exit_handler_owner((const void *)destructor);

	/* Records it after every earlier registration. */
	error = exit_handler_add(&exit_handlers, &handler);

	/* Reports that there was no memory to record it. */
	if (error != 0)
		return -1;

	/* Succeeded: exit() or the object's unloading will run it. */
	return 0;
}

/*
 * Runs the exit handlers of one object, or of all when the handle is NULL.
 *
 * The dynamic loader calls it with an object's handle before it unloads
 * the object.  The handlers run newest first; each is taken out of the list
 * before it is called, so it runs once even if it exits or the object is
 * closed again, and a handler may register or finalize others.  A handler
 * registered while this runs joins the list and is run in its turn.
 */
void
__cxa_finalize(
	void *handle)
{
	struct exit_handler handler;
	int taken;

	/* Runs the object's handlers until none of them is left. */
	for (;;) {
		taken = exit_handler_take(&exit_handlers, handle, &handler);
		if (!taken)
			return;

		/* Runs it after it has left the list, so it runs only once. */
		exit_handler_run(&handler);
	}
}

/*
 * Registers a function for quick_exit() to run.
 *
 * These handlers are separate from the atexit() ones: exit() does not run
 * them, and quick_exit() runs only them, newest first.
 */
int
at_quick_exit(
	void (*fn)(void))
{
	struct exit_handler handler;
	int error;

	/* Rejects a registration with nothing to run. */
	if (fn == NULL)
		return -1;

	/* Describes the plain form; nothing unloads these early. */
	handler.plain = fn;
	handler.with_argument = NULL;
	handler.argument = NULL;
	handler.owner = NULL;

	/* Records it after every earlier quick-exit registration. */
	error = exit_handler_add(&quick_handlers, &handler);

	/* Reports that there was no memory to record it. */
	if (error != 0)
		return -1;

	/* Succeeded: quick_exit() will run it. */
	return 0;
}

/*
 * Lets one thread through to exit() and holds every other one.
 *
 * POSIX has a second exit() wait while the first runs its handlers; the end of
 * the process ends the wait.  A handler that calls exit() itself goes through
 * and runs the handlers that are left.
 */
void
__libc_exit_enter(
	void)
{
	uintptr_t self;
	uintptr_t owner;
	int taken;

	/* The first thread to come goes on. */
	self = (uintptr_t)&errno;
	owner = 0;
	taken = __atomic_compare_exchange_n(&exit_owner, &owner, self, 0,
					    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
	if (taken)
		return;

	/* So does the thread that is in exit() already. */
	if (owner == self)
		return;

	/* Any other sleeps until the process ends; a signal is still handled. */
	for (;;)
		(void)pause();
}

/*
 * Runs every exit handler left, newest first, as exit() does.
 */
void
__libc_run_exit_handlers(
	void)
{
	/* Runs the handlers of every object. */
	__cxa_finalize(NULL);
}

/*
 * Runs every quick-exit handler left, newest first, as quick_exit() does.
 *
 * Each is taken out of the list before it is called, as for exit().
 */
void
__libc_run_quick_exit_handlers(
	void)
{
	struct exit_handler handler;
	int taken;

	/* Runs the newest handler until none is left. */
	for (;;) {
		taken = exit_handler_take(&quick_handlers, NULL, &handler);
		if (!taken)
			return;

		/* Runs it after it has left the list, so it runs only once. */
		exit_handler_run(&handler);
	}
}

/*
 * Ends the process at once, running no handler and flushing no stream.
 */
void
_Exit(
	int status)
{
	/* Leaves through the system call, as the C standard's _Exit() does. */
	_exit(status);
}

/*
 * Runs the quick-exit handlers and ends the process without the exit ones.
 */
void
quick_exit(
	int status)
{
	/* Runs the at_quick_exit() registrations, newest first. */
	__libc_run_quick_exit_handlers();

	/* Ends the process without running the atexit() handlers. */
	_Exit(status);
}

/* Finds the handle of the object an address lies in, NULL without one. */
static void *
exit_handler_owner(
	const void *address)
{
#if defined(KERN_DYNAMIC_LIBC)
	Dl_info information;
	int found;

	/* Looks the address up among the loaded objects. */
	found = dladdr(address, &information);
	if (found == 0)
		return NULL;

	/* The object's ELF header address, its __dso_handle. */
	return information.dli_fbase;
#else
	/* A static program is one object, which nothing unloads. */
	(void)address;
	return NULL;
#endif
}

/*
 * Appends one handler to a list, doubling the list when it is full; -1
 * only when the larger block cannot be allocated.
 */
static int
exit_handler_add(
	struct exit_handler_list *list,
	const struct exit_handler *handler)
{
	struct exit_handler *block;
	struct exit_handler *old_block;
	size_t capacity;
	size_t index;
	int appended;

	/* Tries until the handler is appended or no memory is left. */
	for (;;) {
		/* Appends the handler while there is room, else notes the size. */
		lock_handlers();

		/* Room left in the list takes the handler after the newest. */
		appended = 0;
		capacity = list->capacity;
		if (list->count < list->capacity) {
			list->entries[list->count] = *handler;
			list->count++;
			appended = 1;
		}

		unlock_handlers();

		/* Succeeded at once: the list had room. */
		if (appended)
			return 0;

		/* Refuses a doubling whose byte count would not fit a size_t. */
		if (capacity > SIZE_MAX / 2U / sizeof(struct exit_handler))
			return -1;

		/*
		 * Allocates the doubled block without the lock, which a handler
		 * registered from inside the allocator would otherwise wait on
		 * forever.
		 */
		block = malloc(capacity * 2U * sizeof(struct exit_handler));
		if (block == NULL)
			return -1;

		/*
		 * Moves the list into the new block, unless another registration
		 * doubled it while the lock was free; the loop then retries in
		 * the list as it now is.
		 */
		lock_handlers();

		/* The list still has the size this block was allocated for. */
		old_block = NULL;
		if (list->capacity == capacity) {
			/* Copies the handlers, oldest first, to the new block. */
			for (index = 0; index < list->count; index++)
				block[index] = list->entries[index];

			/* The list lives in the new block from here on. */
			old_block = list->entries;
			list->entries = block;
			list->capacity = capacity * 2U;
			block = NULL;
		}

		unlock_handlers();

		/* Gives back the block another registration made unnecessary. */
		if (block != NULL)
			free(block);

		/* Frees the heap block the list left; the static one stays. */
		if (old_block != NULL && old_block != list->first_block)
			free(old_block);
	}
}

/*
 * Takes the newest handler of an owner, or of any owner when it is NULL,
 * out of a list.  Reports whether there was one.
 */
static int
exit_handler_take(
	struct exit_handler_list *list,
	void *owner,
	struct exit_handler *handler)
{
	size_t index;
	int taken;

	/* Finds the newest match and closes its gap, keeping the order. */
	lock_handlers();

	/* Walks from the newest handler towards the oldest. */
	taken = 0;
	for (index = list->count; index > 0; index--) {
		/* Skips a handler of another object. */
		if (owner != NULL && list->entries[index - 1U].owner != owner)
			continue;

		/* Takes this one and moves the newer ones down over it. */
		*handler = list->entries[index - 1U];
		for (; index < list->count; index++)
			list->entries[index - 1U] = list->entries[index];

		/* The handler has left the list, so nothing runs it again. */
		list->count--;
		taken = 1;
		break;
	}

	unlock_handlers();

	/* Reports whether a handler was taken. */
	return taken;
}

/* Calls a handler taken out of its list, in whichever form it was given. */
static void
exit_handler_run(
	const struct exit_handler *handler)
{
	/* Passes the C++ form its object; the plain form takes nothing. */
	if (handler->with_argument != NULL) {
		handler->with_argument(handler->argument);
	} else {
		handler->plain();
	}
}

void *aligned_alloc(size_t alignment, size_t size)
{
	void *result;

	if (alignment == 0 || (alignment & (alignment - 1)) ||
	    size % alignment != 0) {
		errno = EINVAL;
		return NULL;
	}
	result = heap_aligned_alloc_active(alignment, size);
	if (result == NULL)
		errno = ENOMEM;
	return result;
}

/*
 * POSIX aligned allocation: the alignment is a power of two and a multiple
 * of sizeof(void *), and the size need not be a multiple of it.  errno is
 * left alone; the error is the result.
 */
int posix_memalign(void **memory, size_t alignment, size_t size)
{
	void *result;

	if (memory == NULL || alignment < sizeof(void *) ||
	    (alignment & (alignment - 1)) != 0)
		return EINVAL;
	result = heap_aligned_alloc_active(alignment, size != 0 ? size : 1U);
	if (result == NULL)
		return ENOMEM;
	*memory = result;
	return 0;
}

/*
 * Allocates size bytes at an address that is a multiple of alignment
 * (<malloc.h>; the BSD and GNU libraries' memalign).
 *
 * The alignment is a power of two; another is refused with errno EINVAL,
 * and a failed allocation sets ENOMEM.  The block is freed with free().
 */
void *
memalign(
	size_t alignment,
	size_t size)
{
	void *block;

	/* The alignment has to be a power of two. */
	if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
		errno = EINVAL;
		return NULL;
	}

	/* Takes the block, at least one byte of it. */
	if (size == 0)
		size = 1U;
	block = heap_aligned_alloc_active(alignment, size);
	if (block == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Succeeded: the aligned block. */
	return block;
}

/*
 * Reports how many bytes of a block from malloc, calloc, realloc or the
 * aligned allocators its owner may use (<malloc.h>; the BSD and GNU
 * libraries' malloc_usable_size): at least the size asked for, 0 for a
 * null pointer.
 */
size_t
malloc_usable_size(
	void *pointer)
{
	size_t usable;

	/* A null pointer has no bytes. */
	if (pointer == NULL)
		return 0;

	/* The heap knows the block's size. */
	usable = heap_usable_size_active(pointer);

	/* Reports the bytes. */
	return usable;
}

/*
 * Reports the allocator's totals (<malloc.h>; the GNU library's mallinfo2):
 * the bytes it took from the system, the bytes handed out and not freed,
 * and the mappings taken for one large block each.
 */
struct mallinfo2
mallinfo2(
	void)
{
	struct mallinfo2 info;
	size_t in_use;
	size_t mapped;
	size_t large_count;
	size_t large_bytes;

	/* The fields the allocator has no account of are zero. */
	memset(&info, 0, sizeof(info));

	/* Reads the totals under the lock that guards the heap's changes. */
	heap_active_totals(&in_use, &mapped, &large_count, &large_bytes);

	/* The arena is what the heap took apart from the large blocks' mappings. */
	info.arena = mapped > large_bytes ? mapped - large_bytes : 0;
	info.uordblks = in_use;
	info.fordblks = info.arena > in_use ? info.arena - in_use : 0;
	info.hblks = large_count;
	info.hblkhd = large_bytes;

	/* Reports the totals. */
	return info;
}

/* qsort, qsort_r, heapsort and mergesort are in sort.c. */
void *bsearch(const void *key, const void *base, size_t count, size_t size,
    int (*compare)(const void *, const void *))
{
	const unsigned char *bytes = base;
	while (count) { size_t middle = count / 2; const void *item = bytes + middle * size;
		int order = compare(key, item); if (!order) return (void *)item;
		if (order > 0) { bytes = (const unsigned char *)item + size; count -= middle + 1; }
		else count = middle; }
	return NULL;
}

div_t div(int n, int d) { div_t r = { n / d, n % d }; return r; }
ldiv_t ldiv(long n, long d) { ldiv_t r = { n / d, n % d }; return r; }
lldiv_t lldiv(long long n, long long d)
{ lldiv_t r = { n / d, n % d }; return r; }
long long llabs(long long n) { return n < 0 ? -n : n; }
int mblen(const char *s, size_t n)
{ static mbstate_t state; size_t r; if (!s) { memset(&state, 0, sizeof(state)); return 0; }
	r = mbrlen(s, n, &state); return r == (size_t)-1 || r == (size_t)-2 ? -1 : (int)r; }
int mbtowc(wchar_t *w, const char *s, size_t n)
{ static mbstate_t state; size_t r; if (!s) { memset(&state, 0, sizeof(state)); return 0; }
	r = mbrtowc(w, s, n, &state); return r == (size_t)-1 || r == (size_t)-2 ? -1 : (int)r; }
int wctomb(char *s, wchar_t w)
{ static mbstate_t state; size_t r; if (!s) { memset(&state, 0, sizeof(state)); return 0; }
	r = wcrtomb(s, w, &state); return r == (size_t)-1 ? -1 : (int)r; }
size_t mbstowcs(wchar_t *d, const char *s, size_t n)
{ mbstate_t state = {0}; return mbsrtowcs(d, &s, n, &state); }
size_t wcstombs(char *d, const wchar_t *s, size_t n)
{ mbstate_t state = {0}; return wcsrtombs(d, &s, n, &state); }

void *reallocarray(void *p, size_t n, size_t s)
{ if (n && s > SIZE_MAX / n) { errno = ENOMEM; return NULL; } return realloc(p, n * s); }
void *reallocf(void *p, size_t n)
{ void *r = realloc(p, n); if (!r && p && n != 0) free(p); return r; }
void *recallocarray(void *p, size_t oldn, size_t n, size_t s)
{
	if ((oldn && s > SIZE_MAX / oldn) || (n && s > SIZE_MAX / n)) { errno = ENOMEM; return NULL; }
	size_t oldsize = oldn * s, newsize = n * s; void *r = realloc(p, newsize);
	if (r && newsize > oldsize) memset((unsigned char *)r + oldsize, 0, newsize - oldsize);
	return r;
}

static const char *program_name = "";
const char *getprogname(void) { return program_name; }
void setprogname(const char *name)
{ const char *slash = name ? strrchr(name, '/') : NULL; program_name = name ? (slash ? slash + 1 : name) : ""; }
long long strtonum(const char *s, long long minimum, long long maximum, const char **error)
{
	char *end; long long value; const char *message = NULL; errno = 0;
	value = strtoll(s, &end, 10);
	if (minimum > maximum) message = "invalid";
	else if (end == s || *end) message = "invalid";
	else if (errno == ERANGE || value < minimum) message = "too small";
	else if (value > maximum) message = "too large";
	if (error) *error = message;
	if (message) { errno = !strcmp(message, "invalid") ? EINVAL : ERANGE; return 0; }
	return value;
}

static uint32_t random_state_words[16];
static uint64_t random_counter;
static volatile uint32_t random_lock;
static volatile uint32_t random_reseed;

static uint32_t rotate_left(uint32_t value, unsigned count)
{ return (value << count) | (value >> (32U - count)); }
#define QUARTER(a,b,c,d) do { \
	a += b; d ^= a; d = rotate_left(d, 16); \
	c += d; b ^= c; b = rotate_left(b, 12); \
	a += b; d ^= a; d = rotate_left(d, 8); \
	c += d; b ^= c; b = rotate_left(b, 7); \
} while (0)
static void random_block(unsigned char output[64])
{
	uint32_t x[16];
	for (unsigned i = 0; i < 16; i++) x[i] = random_state_words[i];
	x[12] ^= (uint32_t)random_counter;
	x[13] ^= (uint32_t)(random_counter++ >> 32);
	for (unsigned i = 0; i < 10; i++) {
		QUARTER(x[0],x[4],x[8],x[12]); QUARTER(x[1],x[5],x[9],x[13]);
		QUARTER(x[2],x[6],x[10],x[14]); QUARTER(x[3],x[7],x[11],x[15]);
		QUARTER(x[0],x[5],x[10],x[15]); QUARTER(x[1],x[6],x[11],x[12]);
		QUARTER(x[2],x[7],x[8],x[13]); QUARTER(x[3],x[4],x[9],x[14]);
	}
	for (unsigned i = 0; i < 16; i++) {
		x[i] += random_state_words[i];
		for (unsigned j = 0; j < 4; j++) output[i * 4 + j] = (unsigned char)(x[i] >> (j * 8));
	}
}
#undef QUARTER
static void fallback_random(unsigned char *output, size_t length)
{
	while (__atomic_exchange_n(&random_lock, 1U, __ATOMIC_ACQUIRE) != 0) ;
	if (random_counter == 0 ||
	    __atomic_exchange_n(&random_reseed, 0U, __ATOMIC_ACQ_REL) != 0U) {
		struct timespec real = {0}, monotonic = {0};
		(void)clock_gettime(CLOCK_REALTIME, &real);
		(void)clock_gettime(CLOCK_MONOTONIC, &monotonic);
		uint64_t seed[4] = { (uint64_t)real.tv_sec ^ (uint64_t)real.tv_nsec,
		    (uint64_t)monotonic.tv_sec ^ (uint64_t)monotonic.tv_nsec,
		    (uint64_t)(uintptr_t)&real, (uint64_t)(unsigned)getpid() ^ (uint64_t)clock() };
		static const uint32_t constants[4] = {0x61707865U,0x3320646eU,0x79622d32U,0x6b206574U};
		for (unsigned i = 0; i < 4; i++) random_state_words[i] = constants[i];
		for (unsigned i = 0; i < 8; i++) random_state_words[i + 4] = (uint32_t)(seed[i / 2] >> ((i & 1U) * 32));
		random_state_words[12] = (uint32_t)(uintptr_t)output;
		random_state_words[13] = (uint32_t)((uint64_t)(uintptr_t)output >> 32);
		random_state_words[14] = (uint32_t)length;
		random_state_words[15] = (uint32_t)((uint64_t)length >> 32);
		random_counter = 1;
	}
	while (length) {
		unsigned char block[64]; size_t count = length < sizeof(block) ? length : sizeof(block);
		random_block(block); memcpy(output, block, count); memset_explicit(block, 0, sizeof(block));
		output += count; length -= count;
	}
	__atomic_store_n(&random_lock, 0U, __ATOMIC_RELEASE);
}
/* The kernel generator, 256 bytes a call; the local one only if it fails. */
void arc4random_buf(void *buffer, size_t length)
{
	unsigned char *out = buffer;
	while (length) {
		size_t count = length < 256 ? length : 256;
		if (getentropy(out, count) != 0) break;
		out += count; length -= count;
	}
	if (length) fallback_random(out, length);
}
uint32_t arc4random(void) { uint32_t value; arc4random_buf(&value, sizeof(value)); return value; }
uint32_t arc4random_uniform(uint32_t upper)
{ if (upper < 2) return 0; uint32_t minimum = (uint32_t)(-upper) % upper, value; do value = arc4random(); while (value < minimum); return value % upper; }
void srandomdev(void) { srand(arc4random()); }

extern unsigned __libc_threads_created(void) __attribute__((weak));

/*
 * Whether the fork in progress acquired handler_lock and random_lock.
 *
 * Decided once in __stdlib_fork_prepare() after user atfork prepare handlers
 * have run.  Parent and child consult only this flag and never touch either
 * lock when it is zero, so a single-threaded process that forks from a signal
 * handler resumes and unlocks normally in both processes.
 */
static unsigned stdlib_fork_held;

void __stdlib_fork_prepare(void);
void __stdlib_fork_parent(void);
void __stdlib_fork_child(void);

/*
 * Holds the stdlib spin locks across fork() when the process has threads.
 *
 * Acquiring handler_lock and random_lock before the copy ensures that no
 * other thread is mid-update on the exit-handler table or the fallback
 * random state when the child's address space is snapshotted.  A process
 * that never created a thread skips both locks so a forking signal handler
 * cannot deadlock on its own interrupted frame.
 */
void
__stdlib_fork_prepare(
	void)
{
	/* Records once whether any secondary thread may contend these locks. */
	stdlib_fork_held = 0U;
	if (__libc_threads_created != NULL && __libc_threads_created() != 0U)
		stdlib_fork_held = 1U;

	/* Takes the exit-handler lock first, then the fallback-random lock. */
	if (stdlib_fork_held != 0U) {
		lock_handlers();
		while (__atomic_exchange_n(&random_lock, 1U, __ATOMIC_ACQUIRE) != 0)
			;
	}
}

/*
 * Releases the stdlib spin locks in the parent after fork() (or on failure).
 */
void
__stdlib_fork_parent(
	void)
{
	/* Releases the locks in reverse acquisition order if prepare took them. */
	if (stdlib_fork_held != 0U) {
		stdlib_fork_held = 0U;
		__atomic_store_n(&random_lock, 0U, __ATOMIC_RELEASE);
		unlock_handlers();
	}
}

/*
 * Marks the fallback random state for re-seeding and releases the stdlib spin
 * locks in the child after fork().
 *
 * Setting random_reseed instead of zeroing random_counter lets an interrupted
 * fallback_random() call finish its in-flight generation without repeating a
 * block, while forcing the child's next call to re-seed from its own PID.
 */
void
__stdlib_fork_child(
	void)
{
	/* The child has only the thread that forked, so nobody is in exit() there. */
	__atomic_store_n(&exit_owner, 0U, __ATOMIC_RELEASE);

	/* Marks the fallback random generator to re-seed on the child's next call. */
	__atomic_store_n(&random_reseed, 1U, __ATOMIC_RELEASE);

	/* Releases the locks in reverse acquisition order if prepare took them. */
	if (stdlib_fork_held != 0U) {
		stdlib_fork_held = 0U;
		__atomic_store_n(&random_lock, 0U, __ATOMIC_RELEASE);
		unlock_handlers();
	}
}

/*
 * Runs a command with /bin/sh and waits for it to end, as C and POSIX
 * system() does.
 *
 * While the command runs the process ignores SIGINT and SIGQUIT and the
 * calling thread blocks SIGCHLD.  A cancellation of the thread is taken
 * when the shell ends, once the signals are back.  One that is pending when
 * a caught signal interrupts the wait is taken there: the shell is killed
 * and the signals are put back.
 */
int
system(
	const char *command)
{
	struct system_call_state state;
	struct sigaction action;
	sigset_t waiting;
	pid_t waited;
	int cancel_state;
	int executable;
	int status;
	int error;

	/* A null command only asks whether there is a shell to run one. */
	if (command == NULL) {
		/* Asks whether the shell can be executed. */
		executable = access("/bin/sh", X_OK);
		if (executable != 0)
			return 0;

		/* Succeeded: there is a shell. */
		return 1;
	}

	/* No cancellation may take the thread while the signals are changed. */
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cancel_state);
	system_signals_enter(&state.mask);

	/* Starts the process of the shell. */
	state.child = fork();
	if (state.child < 0) {
		system_signals_leave(&state.mask);
		(void)pthread_setcancelstate(cancel_state, NULL);
		return -1;
	}

	/* The child, where fork() put the caller's actions back, becomes the shell. */
	if (state.child == 0) {
		/* SIGINT stays ignored if the caller ignored it; a handler of the caller never runs here. */
		memset(&action, 0, sizeof(action));
		action.sa_handler = SIG_DFL;
		if (system_interrupt.sa_handler == SIG_IGN)
			action.sa_handler = SIG_IGN;
		(void)sigaction(SIGINT, &action, NULL);

		/* SIGQUIT is treated the same way. */
		action.sa_handler = SIG_DFL;
		if (system_quit.sa_handler == SIG_IGN)
			action.sa_handler = SIG_IGN;
		(void)sigaction(SIGQUIT, &action, NULL);

		/* The shell starts with the caller's mask. */
		(void)pthread_sigmask(SIG_SETMASK, &state.mask, NULL);
		execl("/bin/sh", "sh", "-c", command, (char *)NULL);

		/* The shell could not be executed. */
		_Exit(127);
	}

	/* Takes signals while waiting, but not SIGCHLD, whose handler could reap the shell. */
	waiting = state.mask;
	(void)sigaddset(&waiting, SIGCHLD);
	(void)pthread_sigmask(SIG_SETMASK, &waiting, NULL);

	/* Waits for the shell; a cancellation taken here kills it first. */
	pthread_cleanup_push(system_cancelled, &state);
	for (;;) {
		/* Stops waiting once the shell has been reaped. */
		error = 0;
		waited = waitpid(state.child, &status, 0);
		if (waited >= 0)
			break;

		/* Only an interrupted wait is retried. */
		error = errno;
		if (error != EINTR)
			break;

		/* Lets a pending cancellation be taken before waiting again. */
		(void)pthread_setcancelstate(cancel_state, NULL);
		pthread_testcancel();
		(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
	}
	pthread_cleanup_pop(0);

	/* Puts the signals back, then lets the thread be cancelled again. */
	system_signals_leave(&state.mask);
	(void)pthread_setcancelstate(cancel_state, NULL);

	/* Takes a cancellation sent while the shell ran, which did not interrupt the wait. */
	pthread_testcancel();

	/* Reports a shell whose status could not be had. */
	if (error != 0) {
		errno = error;
		return -1;
	}

	/* Succeeded: reports the wait status of the shell. */
	return status;
}

/* Blocks every signal in the thread and, for the first running command, ignores SIGINT and SIGQUIT. */
static void
system_signals_enter(
	sigset_t *mask)
{
	struct sigaction ignore;
	sigset_t every;

	/* Lets no handler of the caller fork while the lock is held, or run in the shell's process. */
	(void)sigfillset(&every);
	(void)pthread_sigmask(SIG_BLOCK, &every, mask);

	/* Counts this command, ignoring the two signals when it is the only one. */
	__libc_system_lock();

	/* The first command keeps the actions it replaces. */
	if (system_running == 0) {
		memset(&ignore, 0, sizeof(ignore));
		ignore.sa_handler = SIG_IGN;
		(void)sigemptyset(&ignore.sa_mask);
		(void)sigaction(SIGINT, &ignore, &system_interrupt);
		(void)sigaction(SIGQUIT, &ignore, &system_quit);
	}
	system_running++;
	__libc_system_fork_child = system_fork_child;

	__libc_system_unlock();
}

/* Undoes system_signals_enter(), leaving errno as it was. */
static void
system_signals_leave(
	const sigset_t *mask)
{
	sigset_t every;
	int saved_errno;

	/* The caller may be reporting an error. */
	saved_errno = errno;

	/* Lets no handler fork while the lock is held. */
	(void)sigfillset(&every);
	(void)pthread_sigmask(SIG_BLOCK, &every, NULL);

	__libc_system_lock();

	/*
	 * Counts this command out.  The count is already zero in a process that
	 * a signal handler forked during the wait and that then returned here:
	 * the fork put the signals back.
	 */
	if (system_running != 0) {
		system_running--;

		/* No command is left that wants the two signals ignored. */
		if (system_running == 0) {
			(void)sigaction(SIGINT, &system_interrupt, NULL);
			(void)sigaction(SIGQUIT, &system_quit, NULL);
		}
	}

	__libc_system_unlock();

	/* Gives the thread its own mask back; a held SIGCHLD arrives now. */
	(void)pthread_sigmask(SIG_SETMASK, mask, NULL);
	errno = saved_errno;
}

/* Cancellation handler of system(): kills and reaps the shell, then puts the signals back. */
static void
system_cancelled(
	void *state)
{
	struct system_call_state *call_state;
	pid_t waited;
	int error;

	/* A second request must not cut the cleanup short. */
	(void)pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
	call_state = state;

	/* Ends the shell, whose status nobody is going to read. */
	(void)kill(call_state->child, SIGKILL);

	/* Reaps it, however often the wait is interrupted. */
	for (;;) {
		waited = waitpid(call_state->child, NULL, 0);
		if (waited >= 0)
			break;

		/* Any other failure means that there is nothing left to reap. */
		error = errno;
		if (error != EINTR)
			break;
	}

	/* The signals are as they were before this call of system(). */
	system_signals_leave(&call_state->mask);
}

/* In the child of a fork, where no command runs, puts back the signals the parent's commands ignore. */
static void
system_fork_child(
	void)
{
	/* The signals are the process's own when the parent ran no command. */
	if (system_running == 0)
		return;

	/* The threads that would have put them back are not in this process. */
	system_restore_ignored(SIGINT, &system_interrupt);
	system_restore_ignored(SIGQUIT, &system_quit);
	system_running = 0;
}

/* Puts back the action a running command replaced, unless the program has set another since. */
static void
system_restore_ignored(
	int signo,
	const struct sigaction *saved)
{
	struct sigaction current;
	int error;

	/* An action that ignores nothing is the program's own, and stays. */
	error = sigaction(signo, NULL, &current);
	if (error != 0 || current.sa_handler != SIG_IGN)
		return;

	(void)sigaction(signo, saved, NULL);
}

/*
 * Takes the next suboption of a comma-separated list (POSIX getsubopt).
 *
 * The suboption is NAME or NAME=VALUE, up to the next comma, which is
 * overwritten with a NUL; *option moves past it.  *value points to VALUE,
 * or is NULL without one.  The result is the index of NAME in the
 * NULL-ended list of tokens, or -1 when NAME is not there; *value then
 * points to the whole suboption, as glibc and the BSDs leave it.
 */
int
getsubopt(
	char **option,
	char *const *tokens,
	char **value)
{
	char *suboption;
	char *end;
	char *equals;
	size_t name_length;
	size_t token_length;
	int index;
	int found;
	int differs;

	/* The suboption runs to the next comma or to the end of the list. */
	suboption = *option;
	end = strchr(suboption, ',');
	if (end != NULL) {
		*end = '\0';
		*option = end + 1;
	} else {
		*option = suboption + strlen(suboption);
	}

	/* Splits NAME=VALUE at its first equals sign. */
	equals = strchr(suboption, '=');
	if (equals != NULL) {
		name_length = (size_t)(equals - suboption);
		*value = equals + 1;
	} else {
		name_length = strlen(suboption);
		*value = NULL;
	}

	/* Looks NAME up among the tokens, comparing the whole name. */
	found = -1;
	for (index = 0; tokens[index] != NULL; index++) {
		token_length = strlen(tokens[index]);
		if (token_length != name_length)
			continue;

		/* A token of the same length matches when its characters do. */
		differs = memcmp(tokens[index], suboption, name_length);
		if (differs == 0) {
			found = index;
			break;
		}
	}

	/* NAME is not a token: the caller sees the whole suboption. */
	if (found < 0) {
		*value = suboption;
		return -1;
	}

	/* Succeeded: the index of the token. */
	return found;
}

/*
 * Stack canary value checked by compiler-emitted stack protector epilogues.
 *
 * Contains a NUL byte, newline, and 0xff to stop common string-overrun
 * payloads while remaining non-zero.
 */
extern uintptr_t __stack_chk_guard;
#if UINTPTR_MAX > 0xffffffffUL
uintptr_t __stack_chk_guard = (uintptr_t)0x5a4253440a0dff00ULL;
#else
uintptr_t __stack_chk_guard = (uintptr_t)0x0a0dff00UL;
#endif

void __stack_chk_fail(void) __attribute__((__noreturn__));

/*
 * Aborts the process when a stack protector check detects corruption.
 */
void __attribute__((__noreturn__))
__stack_chk_fail(
	void)
{
	static const char message[] = "stack smashing detected\n";
	ssize_t ignored;

	/* Writes directly to stderr without touching stdio or the heap. */
	ignored = write(STDERR_FILENO, message, sizeof(message) - 1U);
	(void)ignored;

	/* Terminates immediately. */
	abort();
}
