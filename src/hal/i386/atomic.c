/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The i386 atomic-operation implementation.
 */

#include <hal/hal.h>

#include "atomic-guard.h"
#include "defs.h"
#include "smp.h"

/*
 * The serialization region's entry points, declared as the macros of
 * <hal/atomic.h> declare them, so that a definition which drifts from the
 * macros does not compile.
 */
HAL_ATOMIC_ENTER_DECLARE();

#if !defined(__GCC_HAVE_SYNC_COMPARE_AND_SWAP_4)
/*
 * The compiler's atomic runtime, for a kernel built for the i386 itself.
 *
 * The i386 has no CMPXCHG or XADD, so the compiler turns every atomic
 * operation of the kernel -- the loads and the stores included -- into a call
 * to one of these functions (the libatomic interface).  Each one does its
 * work inside the serialization region that the HAL's own atomic macros use,
 * so the two kinds of operation exclude each other, and the region's IRQ mask
 * keeps an interrupt handler out of an operation it interrupted.  The memory
 * order arguments need nothing more: entering and leaving the region are full
 * barriers.  The 4-byte load is the exception: one aligned load is already
 * indivisible against every operation of the region, which the kernel issues
 * most often, so it reads the word directly.
 *
 * Only the functions the kernel calls are here; a new one is added when the
 * kernel's link names it as undefined.  The C names differ from the names the
 * compiler reserves, and assembler labels give the interface names.
 */
uint32_t hal_atomic_runtime_load_4(const volatile void *object, int order) __asm__("__atomic_load_4");
void hal_atomic_runtime_store_4(volatile void *object, uint32_t value, int order) __asm__("__atomic_store_4");
uint32_t hal_atomic_runtime_exchange_4(volatile void *object, uint32_t value, int order) __asm__("__atomic_exchange_4");
bool hal_atomic_runtime_compare_exchange_4(volatile void *object, void *expected, uint32_t desired, int success_order, int failure_order) __asm__("__atomic_compare_exchange_4");
uint32_t hal_atomic_runtime_fetch_add_4(volatile void *object, uint32_t operand, int order) __asm__("__atomic_fetch_add_4");
uint32_t hal_atomic_runtime_fetch_sub_4(volatile void *object, uint32_t operand, int order) __asm__("__atomic_fetch_sub_4");
uint32_t hal_atomic_runtime_fetch_or_4(volatile void *object, uint32_t operand, int order) __asm__("__atomic_fetch_or_4");
void hal_atomic_runtime_store(size_t size, volatile void *object, const void *value, int order) __asm__("__atomic_store");
void hal_atomic_runtime_exchange(size_t size, volatile void *object, const void *value, void *result, int order) __asm__("__atomic_exchange");
uint8_t hal_atomic_runtime_load_1(const volatile void *object, int order) __asm__("__atomic_load_1");
void hal_atomic_runtime_store_1(volatile void *object, uint8_t value, int order) __asm__("__atomic_store_1");
uint16_t hal_atomic_runtime_load_2(const volatile void *object, int order) __asm__("__atomic_load_2");
void hal_atomic_runtime_store_2(volatile void *object, uint16_t value, int order) __asm__("__atomic_store_2");
uint64_t hal_atomic_runtime_load_8(const volatile void *object, int order) __asm__("__atomic_load_8");
void hal_atomic_runtime_store_8(volatile void *object, uint64_t value, int order) __asm__("__atomic_store_8");
uint64_t hal_atomic_runtime_fetch_add_8(volatile void *object, uint64_t operand, int order) __asm__("__atomic_fetch_add_8");
#endif

#if !defined(__GCC_HAVE_SYNC_COMPARE_AND_SWAP_8)
/*
 * The part of the runtime that a 486 needs too.  It has CMPXCHG but not
 * CMPXCHG8B, so the compiler calls these for a 64-bit object, whose
 * alignment on the i386 is only 4 bytes.
 */
void hal_atomic_runtime_load(size_t size, const volatile void *object, void *result, int order) __asm__("__atomic_load");
bool hal_atomic_runtime_compare_exchange(size_t size, volatile void *object, void *expected, const void *desired, int success_order, int failure_order) __asm__("__atomic_compare_exchange");

static void runtime_bytes_copy(volatile uint8_t *destination, const volatile uint8_t *source, size_t size);
static bool runtime_bytes_equal(const volatile uint8_t *left, const volatile uint8_t *right, size_t size);
#endif

#if !defined(HAL_CPU_UP)
/*
 * The guard that serializes the atomic regions of every CPU.
 *
 * The i386 HAL emulates its atomic operations in regions, on every
 * processor from the 386 up, and once a second CPU runs every region
 * takes this word.  The word is zero when it is free and holds the
 * token of the CPU in the region otherwise.  LOCK CMPXCHG tests the word
 * and stores the token as one instruction, so the word always names its
 * holder.  It is a 486 instruction; it runs only after i386_smp_started is
 * set, which a 386 never reaches, as starting a second CPU needs a local
 * APIC that no 386 machine has.
 *
 * IRQs are disabled before the guard is taken, so no interrupt enters a
 * region of its own CPU.  An NMI, a machine check or a processor fault
 * still can: such an entry finds its own token in the word and goes on
 * without waiting, still excluded from every other CPU by the region it
 * interrupted.  It is not atomic against that region itself.  The only
 * entry that returns to the region, an NMI that is only noted, writes
 * nothing such a region touches; every other one never returns and gives
 * the guard up first (i386_atomic_guard_abandon()), so that the other
 * CPUs do not wait for a CPU that has stopped.
 *
 * A region never enters another one, as the macros and the functions
 * below touch only plain memory inside it.  So finding its own token
 * always means one of those entries; a recursion of ordinary code, which
 * <hal/atomic.h> forbids, is not caught here.
 */
static volatile unsigned atomic_guard;

static unsigned atomic_cpu_token(void);
static unsigned atomic_guard_take(unsigned token);
static unsigned atomic_guard_release(unsigned token);
static uintptr_t atomic_guard_enter(uintptr_t cookie, unsigned token);
static void atomic_guard_leave(unsigned token);

#if defined(I386_ATOMIC_GUARD_TEST)
unsigned i386_atomic_guard_test_token(void);
#endif
#endif

/*
 * The cookie bits: interrupts were enabled on entry, and the region took
 * the guard.  The guard is needed only once a second CPU may run; until
 * then the IRQ mask alone excludes every other operation.
 */
#define ATOMIC_COOKIE_IF	1U
#define ATOMIC_COOKIE_GUARD	2U

/*
 * Acquires the i386 atomic-operation guard.
 */
uintptr_t
hal_atomic_enter(
	void)
{
	uintptr_t cookie;
	uint32_t flags;
#if !defined(HAL_CPU_UP)
	unsigned token;
#endif

	/*
	 * Preserves the caller's interrupt state while acquiring the guard.
	 * EFLAGS is read and IF cleared in line: every lock and atomic
	 * operation of the kernel enters here, and on a 386 the calls cost
	 * more than the work.
	 */
	__asm__ volatile("pushfl\n\tpopl %0\n\tcli"
			 : "=r"(flags)
			 :
			 : "memory");
	cookie = 0U;
	if ((flags & EFLAGS_IF) != 0)
		cookie = ATOMIC_COOKIE_IF;

#if !defined(HAL_CPU_UP)
	/* Nothing else can run while only this CPU does. */
	if (!i386_smp_started)
		return cookie;

	/* Waits until this CPU holds the guard, or finds that its own region already does. */
	token = atomic_cpu_token();
	cookie = atomic_guard_enter(cookie, token);
#endif

	/* Returns the saved interrupt-state cookie. */
	return cookie;
}

/*
 * Releases the i386 atomic-operation guard.
 */
void
hal_atomic_leave(
	uintptr_t cookie)
{
#if !defined(HAL_CPU_UP)
	unsigned token;

	/* Releases the guard the region took, and checks this CPU held it. */
	if ((cookie & ATOMIC_COOKIE_GUARD) != 0U) {
		token = atomic_cpu_token();
		atomic_guard_leave(token);
	} else {
		/* Keeps the region's accesses before the end of the region. */
		__asm__ volatile("" : : : "memory");
	}
#else
	/* Keeps the region's accesses before the end of the region. */
	__asm__ volatile("" : : : "memory");
#endif

	/* Restores interrupts only when they were enabled on entry. */
	if ((cookie & ATOMIC_COOKIE_IF) != 0U)
		__asm__ volatile("sti" : : : "memory");
}

#if !defined(HAL_CPU_UP)
/*
 * Gives up the atomic-operation guard when the calling CPU holds it.
 *
 * Called with interrupts disabled, only by a path that never returns to the
 * code it interrupted.  It leaves a guard that another CPU holds, or that
 * nobody holds, as it is.
 */
void
i386_atomic_guard_abandon(
	void)
{
	unsigned token;
	unsigned found;

	/* A 386 never runs the 486 instruction below: the guard is taken only after a second CPU starts. */
	if (!i386_smp_started)
		return;

	/* Leaves the guard alone when another CPU holds it or it is free. */
	token = atomic_cpu_token();
	found = atomic_guard_release(token);
	UNUSED_PARAMETER(found);
}

/*
 * Reports the calling CPU's guard token: the base of the descriptor
 * table it runs on, which is never zero.  i386_percpu_init() gives each
 * CPU a table of its own before the CPU takes the guard: the boot CPU
 * loads its table before i386_smp_started is set, and an application
 * CPU loads its table first, except for the HAL_FATAL of an invalid
 * entry, which runs on the start-up trampoline's table; the boot CPU
 * starts one application CPU at a time, so that table also names one
 * CPU.  SGDT reads no device register and cannot fault in ring 0.
 */
static unsigned
atomic_cpu_token(
	void)
{
#if defined(I386_ATOMIC_GUARD_TEST)
	return i386_atomic_guard_test_token();
#else
	struct atomic_gdtr {
		uint16_t limit;
		uint32_t base;
	} __attribute__((packed)) gdtr;

	/* Reads the base of the descriptor table of this CPU. */
	__asm__ volatile("sgdt %0" : "=m"(gdtr));
	return gdtr.base;
#endif
}

/*
 * Takes the guard for a CPU.
 *
 * Returns 0 when this call took it, and 1 when this CPU already held it.
 */
static unsigned
atomic_guard_take(
	unsigned token)
{
	unsigned found;

	for (;;) {
		/* Stores this CPU's token where the word is free, as one instruction. */
		found = 0U;
		__asm__ volatile("lock cmpxchgl %2, %1"
		    : "+a"(found), "+m"(atomic_guard)
		    : "r"(token)
		    : "memory", "cc");

		/* Took the guard. */
		if (found == 0U)
			return 0U;

		/* An NMI, machine check or fault inside this CPU's own region. */
		if (found == token)
			return 1U;

		/* Waits with plain loads until the word looks free, then tries again. */
		do {
			hal_atomic_relax();
		} while (atomic_guard != 0U);
	}
}

/*
 * Releases the guard for a CPU, only when the word holds its token.
 *
 * Returns the value the word held.
 */
static unsigned
atomic_guard_release(
	unsigned token)
{
	unsigned found;

	/* Stores zero only where the word still holds this CPU's token. */
	found = token;
	__asm__ volatile("lock cmpxchgl %2, %1"
	    : "+a"(found), "+m"(atomic_guard)
	    : "r"(0U)
	    : "memory", "cc");

	/* Reports what the word held. */
	return found;
}

/*
 * Takes the guard for a region and tells the cookie whether the region owns it.
 */
static uintptr_t
atomic_guard_enter(
	uintptr_t cookie,
	unsigned token)
{
	unsigned nested;

	nested = atomic_guard_take(token);

	/* The interrupted region of this CPU keeps the guard and releases it. */
	if (nested != 0U)
		return cookie;

	/* Succeeded: the region releases the guard it took. */
	return cookie | ATOMIC_COOKIE_GUARD;
}

/*
 * Releases the guard the region took.
 */
static void
atomic_guard_leave(
	unsigned token)
{
	unsigned found;

	found = atomic_guard_release(token);

	/* Rejects a release by a CPU which did not hold the guard. */
	if (found != token)
		__builtin_trap();
}
#endif

#if !defined(__GCC_HAVE_SYNC_COMPARE_AND_SWAP_4)
/*
 * Loads a 4-byte atomic object.
 */
uint32_t
hal_atomic_runtime_load_4(
	const volatile void *object,
	int order)
{
	const volatile uint32_t *word;
	uint32_t value;

	UNUSED_PARAMETER(order);

	word = object;

	/*
	 * Reads the object with one plain load.  An aligned 4-byte load is a
	 * single bus access on every x86, so it sees the whole value before
	 * or after any operation of the serialization region, which writes
	 * the word with one store; and x86 keeps loads in program order, so
	 * the load acquires.  The barriers keep the compiler from moving
	 * other accesses across it.
	 */
	__asm__ volatile("" : : : "memory");
	value = *word;
	__asm__ volatile("" : : : "memory");

	/* Reports the value the object held. */
	return value;
}

/*
 * Stores a 4-byte atomic object.
 */
void
hal_atomic_runtime_store_4(
	volatile void *object,
	uint32_t value,
	int order)
{
	volatile uint32_t *word;
	uintptr_t cookie;

	UNUSED_PARAMETER(order);

	word = object;

	/* Writes the object while no other atomic operation can touch it. */
	cookie = hal_atomic_enter();
	*word = value;
	hal_atomic_leave(cookie);
}

/*
 * Exchanges a 4-byte atomic object with a value.
 */
uint32_t
hal_atomic_runtime_exchange_4(
	volatile void *object,
	uint32_t value,
	int order)
{
	volatile uint32_t *word;
	uintptr_t cookie;
	uint32_t previous;

	UNUSED_PARAMETER(order);

	word = object;

	/* Replaces the object and keeps what it held, as one operation. */
	cookie = hal_atomic_enter();
	previous = *word;
	*word = value;
	hal_atomic_leave(cookie);

	/* Reports the value the object held before. */
	return previous;
}

/*
 * Stores a value into a 4-byte atomic object that holds an expected value.
 *
 * When the object holds another value, that value is written back to the
 * expected value instead.
 */
bool
hal_atomic_runtime_compare_exchange_4(
	volatile void *object,
	void *expected,
	uint32_t desired,
	int success_order,
	int failure_order)
{
	volatile uint32_t *word;
	uint32_t *expected_word;
	uintptr_t cookie;
	uint32_t current;
	bool exchanged;

	UNUSED_PARAMETER(success_order);
	UNUSED_PARAMETER(failure_order);

	word = object;
	expected_word = expected;

	/* Compares and, on a match, stores as one operation. */
	cookie = hal_atomic_enter();
	current = *word;
	exchanged = false;
	if (current == *expected_word) {
		*word = desired;
		exchanged = true;
	}
	hal_atomic_leave(cookie);

	/* Hands the value found back to a caller whose expectation failed. */
	if (!exchanged) {
		*expected_word = current;
		return false;
	}

	/* Succeeded: the object now holds the desired value. */
	return true;
}

/*
 * Adds to a 4-byte atomic object.
 */
uint32_t
hal_atomic_runtime_fetch_add_4(
	volatile void *object,
	uint32_t operand,
	int order)
{
	volatile uint32_t *word;
	uintptr_t cookie;
	uint32_t previous;

	UNUSED_PARAMETER(order);

	word = object;

	/* Reads and updates the object as one operation. */
	cookie = hal_atomic_enter();
	previous = *word;
	*word = previous + operand;
	hal_atomic_leave(cookie);

	/* Reports the value the object held before. */
	return previous;
}

/*
 * Subtracts from a 4-byte atomic object.
 */
uint32_t
hal_atomic_runtime_fetch_sub_4(
	volatile void *object,
	uint32_t operand,
	int order)
{
	volatile uint32_t *word;
	uintptr_t cookie;
	uint32_t previous;

	UNUSED_PARAMETER(order);

	word = object;

	/* Reads and updates the object as one operation. */
	cookie = hal_atomic_enter();
	previous = *word;
	*word = previous - operand;
	hal_atomic_leave(cookie);

	/* Reports the value the object held before. */
	return previous;
}

/*
 * Sets bits in a 4-byte atomic object.
 */
uint32_t
hal_atomic_runtime_fetch_or_4(
	volatile void *object,
	uint32_t operand,
	int order)
{
	volatile uint32_t *word;
	uintptr_t cookie;
	uint32_t previous;

	UNUSED_PARAMETER(order);

	word = object;

	/* Reads and updates the object as one operation. */
	cookie = hal_atomic_enter();
	previous = *word;
	*word = previous | operand;
	hal_atomic_leave(cookie);

	/* Reports the value the object held before. */
	return previous;
}

/*
 * Stores an atomic object of any size.
 */
void
hal_atomic_runtime_store(
	size_t size,
	volatile void *object,
	const void *value,
	int order)
{
	uintptr_t cookie;

	UNUSED_PARAMETER(order);

	/* Copies the value in while no other atomic operation can touch it. */
	cookie = hal_atomic_enter();
	runtime_bytes_copy(object, value, size);
	hal_atomic_leave(cookie);
}

/*
 * Exchanges an atomic object of any size with a value.
 */
void
hal_atomic_runtime_exchange(
	size_t size,
	volatile void *object,
	const void *value,
	void *result,
	int order)
{
	uintptr_t cookie;

	UNUSED_PARAMETER(order);

	/* Copies the old object out and the value in, as one operation. */
	cookie = hal_atomic_enter();
	runtime_bytes_copy(result, object, size);
	runtime_bytes_copy(object, value, size);
	hal_atomic_leave(cookie);
}

/*
 * Loads a 1-byte atomic object.
 */
uint8_t
hal_atomic_runtime_load_1(
	const volatile void *object,
	int order)
{
	uint8_t value;

	/* Copies the object out under the serialization region. */
	hal_atomic_runtime_load(sizeof(value), object, &value, order);

	/* Reports the value the object held. */
	return value;
}

/*
 * Stores a 1-byte atomic object.
 */
void
hal_atomic_runtime_store_1(
	volatile void *object,
	uint8_t value,
	int order)
{
	/* Copies the value in under the serialization region. */
	hal_atomic_runtime_store(sizeof(value), object, &value, order);
}

/*
 * Loads a 2-byte atomic object.
 */
uint16_t
hal_atomic_runtime_load_2(
	const volatile void *object,
	int order)
{
	uint16_t value;

	/* Copies the object out under the serialization region. */
	hal_atomic_runtime_load(sizeof(value), object, &value, order);

	/* Reports the value the object held. */
	return value;
}

/*
 * Stores a 2-byte atomic object.
 */
void
hal_atomic_runtime_store_2(
	volatile void *object,
	uint16_t value,
	int order)
{
	/* Copies the value in under the serialization region. */
	hal_atomic_runtime_store(sizeof(value), object, &value, order);
}

/*
 * Loads an 8-byte atomic object.
 */
uint64_t
hal_atomic_runtime_load_8(
	const volatile void *object,
	int order)
{
	uint64_t value;

	/* Copies the object out under the serialization region. */
	hal_atomic_runtime_load(sizeof(value), object, &value, order);

	/* Reports the value the object held. */
	return value;
}

/*
 * Stores an 8-byte atomic object.
 */
void
hal_atomic_runtime_store_8(
	volatile void *object,
	uint64_t value,
	int order)
{
	/* Copies the value in under the serialization region. */
	hal_atomic_runtime_store(sizeof(value), object, &value, order);
}

/*
 * Adds to an 8-byte atomic object.
 */
uint64_t
hal_atomic_runtime_fetch_add_8(
	volatile void *object,
	uint64_t operand,
	int order)
{
	volatile uint64_t *word;
	uintptr_t cookie;
	uint64_t previous;

	UNUSED_PARAMETER(order);

	word = object;

	/* Reads and updates the object as one operation. */
	cookie = hal_atomic_enter();
	previous = *word;
	*word = previous + operand;
	hal_atomic_leave(cookie);

	/* Reports the value the object held before. */
	return previous;
}
#endif

#if !defined(__GCC_HAVE_SYNC_COMPARE_AND_SWAP_8)
/*
 * Loads an atomic object of any size.
 */
void
hal_atomic_runtime_load(
	size_t size,
	const volatile void *object,
	void *result,
	int order)
{
	uintptr_t cookie;

	UNUSED_PARAMETER(order);

	/* Copies the object out while no other atomic operation can touch it. */
	cookie = hal_atomic_enter();
	runtime_bytes_copy(result, object, size);
	hal_atomic_leave(cookie);
}

/*
 * Stores a value into an atomic object of any size that holds an expected
 * value.
 *
 * When the object holds another value, that value is copied to the expected
 * value instead.
 */
bool
hal_atomic_runtime_compare_exchange(
	size_t size,
	volatile void *object,
	void *expected,
	const void *desired,
	int success_order,
	int failure_order)
{
	uintptr_t cookie;
	bool exchanged;

	UNUSED_PARAMETER(success_order);
	UNUSED_PARAMETER(failure_order);

	/* Compares and then stores or reports, as one operation. */
	cookie = hal_atomic_enter();
	exchanged = runtime_bytes_equal(object, expected, size);
	if (exchanged)
		runtime_bytes_copy(object, desired, size);
	else
		runtime_bytes_copy(expected, object, size);
	hal_atomic_leave(cookie);

	/* Reports a caller whose expectation failed. */
	if (!exchanged)
		return false;

	/* Succeeded: the object now holds the desired value. */
	return true;
}

/* Copies an object's bytes inside the serialization region. */
static void
runtime_bytes_copy(
	volatile uint8_t *destination,
	const volatile uint8_t *source,
	size_t size)
{
	size_t index;

	/* Copies byte by byte, as the operands have any size and alignment. */
	for (index = 0; index < size; index++)
		destination[index] = source[index];
}

/* Compares an object with a value inside the serialization region. */
static bool
runtime_bytes_equal(
	const volatile uint8_t *left,
	const volatile uint8_t *right,
	size_t size)
{
	size_t index;

	/* Finds the first byte that differs. */
	for (index = 0; index < size; index++) {
		if (left[index] != right[index])
			return false;
	}

	/* Succeeded: every byte is equal. */
	return true;
}
#endif
