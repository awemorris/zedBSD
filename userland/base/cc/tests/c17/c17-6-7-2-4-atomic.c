/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C17 conformance: _Atomic and <stdatomic.h>.
 *
 * Clauses: 6.7.2.4, 6.7.3, 6.2.5, 6.5.16.2, 7.17.
 *
 * The first groups of checks run in one thread and look at the values the
 * operations leave and return.  The last group starts two threads with
 * thrd_create and checks that no update is lost, so that the program needs a
 * guest or a machine that runs threads.
 */

#include <limits.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <threads.h>

#include "c17check.h"

/* A structure small enough to be an atomic object that is loaded and stored whole. */
struct atomic_pair {
	int left;
	int right;
};

/*
 * The conditional directives the lock-free macros are used in.
 *
 * Values referenced: [C17] 7.17.1p3 (the lock-free macros expand to constant
 * expressions suitable for use in #if preprocessing directives) and 7.17.5p1
 * (0 means never lock-free, 1 sometimes, 2 always).
 */
#if ATOMIC_BOOL_LOCK_FREE >= 0 && ATOMIC_CHAR_LOCK_FREE >= 0 && ATOMIC_CHAR16_T_LOCK_FREE >= 0 && \
    ATOMIC_CHAR32_T_LOCK_FREE >= 0 && ATOMIC_WCHAR_T_LOCK_FREE >= 0 && ATOMIC_SHORT_LOCK_FREE >= 0 && \
    ATOMIC_INT_LOCK_FREE >= 0 && ATOMIC_LONG_LOCK_FREE >= 0 && ATOMIC_LLONG_LOCK_FREE >= 0 && \
    ATOMIC_POINTER_LOCK_FREE >= 0 && ATOMIC_INT_LOCK_FREE <= 2
#define LOCK_FREE_MACROS_USABLE 1
#else
#define LOCK_FREE_MACROS_USABLE 0
#endif

/*
 * The value the lock-free macros have on the target.
 *
 * LOCK_FREE_NARROW is the value of the macros of the types up to the size of a
 * long and a pointer on the 32-bit targets (and of every type on the LP64
 * targets, where the 8-byte operations are lock-free), and LOCK_FREE_LLONG that
 * of long long.  A macro is 2 when the target does an operation of that size in
 * its own instructions and 1 when it calls the C library.  The default is the
 * LP64 targets.  ppc32 and m68k do 4 bytes in instructions and 8 bytes in the
 * library.  i386 does 4 bytes from the 486 (cmpxchg, xadd) and 8 bytes from the
 * 586 (cmpxchg8b), and below the 486 every operation is in the library.
 */
#if defined(__i386__)
#if defined(__i586__) || defined(__i686__)
#define LOCK_FREE_NARROW 2
#define LOCK_FREE_LLONG 2
#elif defined(__i486__)
#define LOCK_FREE_NARROW 2
#define LOCK_FREE_LLONG 1
#else
#define LOCK_FREE_NARROW 1
#define LOCK_FREE_LLONG 1
#endif
#elif defined(__m68k__) || (defined(__powerpc__) && !defined(__powerpc64__))
#define LOCK_FREE_NARROW 2
#define LOCK_FREE_LLONG 1
#else
#define LOCK_FREE_NARROW 2
#define LOCK_FREE_LLONG 2
#endif

/* How many times each thread adds one with atomic_fetch_add. */
#define FETCH_ROUNDS 100000

/* How many times each thread adds one with a compare-and-exchange loop. */
#define CAS_ROUNDS 50000

/* How many times each thread adds one with the increment operator. */
#define OPERATOR_ROUNDS 50000

/* How many times each thread adds one to the counter its spin lock guards. */
#define GUARDED_ROUNDS 20000

/* The counter the threads add to with atomic_fetch_add. */
static atomic_int fetch_counter;

/* The counter the threads add to with a compare-and-exchange loop. */
static atomic_int cas_counter;

/* The counter the threads add to with the increment operator of an atomic object. */
static _Atomic int operator_counter;

/* The spin lock of the guarded counter; it starts clear. */
static atomic_flag spin_lock = ATOMIC_FLAG_INIT;

/* A plain counter that only the thread holding the spin lock changes. */
static int guarded_counter;

/* How many groups of checks ran, so that a group left out of main shows. */
static int groups_run;

/* Checks the types the header names and the types of atomic expressions. */
static void check_types(void);

/* Checks the load, store, exchange and compare-exchange operations. */
static void check_basic_operations(void);

/* Checks the fetch operations and their results on several integer types. */
static void check_fetch_operations(void);

/* Checks the operations that take an explicit memory order. */
static void check_explicit_orders(void);

/* Checks the operators applied to atomic objects of integer and pointer types, and the whole-object operations on a floating one. */
static void check_operators(void);

/* Checks the atomic flag, the fences, the initialization and the lock-free query. */
static void check_flag_fence_and_query(void);

/* Adds to the counters in each new thread. */
static int thread_start(void *argument);

/* Checks that two threads that update the same objects lose no update. */
static void check_two_threads(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_types();
	check_basic_operations();
	check_fetch_operations();
	check_explicit_orders();
	check_operators();
	check_flag_fence_and_query();
	check_two_threads();

	/* Confirms that every group of checks ran. */
	C17_CHECK(groups_run == 7);

	/* Reports the checks of this program. */
	status = c17_finish("c17-6-7-2-4-atomic");

	/* Ends with the status of the checks. */
	return status;
}

/* Checks the types the header names and the types of atomic expressions. */
static void
check_types(void)
{
	atomic_int named_int;
	_Atomic int keyword_int;
	_Atomic(int) specifier_int;
	int *_Atomic qualified_pointer;
	_Atomic(int *) specified_pointer;

	/* Gives the objects a value, so that the types are those of used objects. */
	atomic_init(&named_int, 1);
	atomic_init(&keyword_int, 2);
	atomic_init(&specifier_int, 3);
	qualified_pointer = NULL;
	specified_pointer = NULL;

	/* 7.17.6p1: atomic_int is the type _Atomic int, which the type specifier form _Atomic(int) also names. */
	C17_CHECK(_Generic(&named_int, _Atomic int *: 1, default: 0) == 1);
	C17_CHECK(_Generic(&keyword_int, _Atomic int *: 1, default: 0) == 1);
	C17_CHECK(_Generic(&specifier_int, _Atomic int *: 1, default: 0) == 1);

	/* 6.7.2.4p4 and 6.7.3p6: the qualifier on a pointer and the specifier of a pointer type name one type. */
	C17_CHECK(_Generic(&qualified_pointer, _Atomic(int *) *: 1, default: 0) == 1);
	C17_CHECK(_Generic(&specified_pointer, _Atomic(int *) *: 1, default: 0) == 1);

	/* 6.2.5p27: an atomic type is a type of its own, different from the type it qualifies. */
	C17_CHECK(_Generic(&named_int, int *: 1, default: 2) == 2);

	/* 6.3.2.1p2: the lvalue conversion of an atomic object gives a value of the non-atomic version of the type. */
	C17_CHECK(_Generic(named_int, int: 1, default: 2) == 1);
	C17_CHECK(_Generic(keyword_int, int: 1, default: 2) == 1);

	/* 7.17.6p1: the other atomic type names stand for the atomic version of their direct type. */
	C17_CHECK(_Generic((atomic_bool *)0, _Atomic _Bool *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_char *)0, _Atomic char *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_schar *)0, _Atomic signed char *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_uchar *)0, _Atomic unsigned char *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_short *)0, _Atomic short *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_ushort *)0, _Atomic unsigned short *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_uint *)0, _Atomic unsigned int *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_long *)0, _Atomic long *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_ulong *)0, _Atomic unsigned long *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_llong *)0, _Atomic long long *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_ullong *)0, _Atomic unsigned long long *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_size_t *)0, _Atomic size_t *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_ptrdiff_t *)0, _Atomic ptrdiff_t *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_intptr_t *)0, _Atomic intptr_t *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_uintptr_t *)0, _Atomic uintptr_t *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_intmax_t *)0, _Atomic intmax_t *: 1, default: 0) == 1);
	C17_CHECK(_Generic((atomic_uintmax_t *)0, _Atomic uintmax_t *: 1, default: 0) == 1);

	/* 7.17.6p2 (recommended practice): an atomic integer type has the size of the regular type, as these implementations do. */
	C17_CHECK(sizeof(atomic_char) == sizeof(char));
	C17_CHECK(sizeof(atomic_short) == sizeof(short));
	C17_CHECK(sizeof(atomic_int) == sizeof(int));
	C17_CHECK(sizeof(atomic_long) == sizeof(long));
	C17_CHECK(sizeof(atomic_llong) == sizeof(long long));
	C17_CHECK(sizeof(atomic_size_t) == sizeof(size_t));
	C17_CHECK(sizeof(_Atomic double) == sizeof(double));
	C17_CHECK(sizeof(_Atomic(int *)) == sizeof(int *));

#if defined(__i386__) || defined(__m68k__)
	/*
	 * 7.17.6p1 (implementation-defined): an atomic type of 1, 2, 4 or 8 bytes is aligned to its size, which
	 * is more than the regular type's alignment on i386 (long long and double at 4) and m68k (everything at 2).
	 */
	C17_CHECK(_Alignof(atomic_int) == 4);
	C17_CHECK(_Alignof(atomic_long) == 4);
	C17_CHECK(_Alignof(atomic_llong) == 8);
	C17_CHECK(_Alignof(_Atomic double) == 8);
#else
	/* 7.17.6p1 (implementation-defined): the alignment equals that of the regular type for the types up to eight bytes. */
	C17_CHECK(_Alignof(atomic_int) == _Alignof(int));
	C17_CHECK(_Alignof(atomic_long) == _Alignof(long));
	C17_CHECK(_Alignof(atomic_llong) == _Alignof(long long));
	C17_CHECK(_Alignof(_Atomic double) == _Alignof(double));
#endif

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the load, store, exchange and compare-exchange operations. */
static void
check_basic_operations(void)
{
	atomic_int value = 42;
	atomic_bool flag;
	struct atomic_pair stored_pair;
	struct atomic_pair loaded_pair;
	_Atomic(struct atomic_pair) shared_pair;
	int expected;
	int desired;
	int old_value;
	int exchanged;
	int stored;

	/* 6.7.9p11: an atomic object is initialized by an initializer, as the example of 7.17.2.1 does. */
	C17_CHECK(atomic_load(&value) == 42);

	/* 7.17.7.1p2 and 7.17.7.2p3: a store replaces the value, a load returns the value stored. */
	atomic_store(&value, 7);
	C17_CHECK(atomic_load(&value) == 7);

	/* 7.17.7.3p3: an exchange stores the new value and returns the value from before. */
	old_value = atomic_exchange(&value, 9);
	C17_CHECK(old_value == 7);
	C17_CHECK(atomic_load(&value) == 9);

	/* 7.17.7.4p3: when the object holds the expected value, it takes the desired one and the result is true. */
	expected = 9;
	desired = 20;
	exchanged = atomic_compare_exchange_strong(&value, &expected, desired);
	C17_CHECK(exchanged == 1);
	C17_CHECK(atomic_load(&value) == 20);
	C17_CHECK(expected == 9);

	/* 7.17.7.4p3: when it does not, the object keeps its value, the expected value becomes the value found and the result is false. */
	expected = 9;
	desired = 30;
	exchanged = atomic_compare_exchange_strong(&value, &expected, desired);
	C17_CHECK(exchanged == 0);
	C17_CHECK(atomic_load(&value) == 20);
	C17_CHECK(expected == 20);

	/* 7.17.7.4p5 and its example: a weak compare-and-exchange is used in a loop; here it ends with 20 + 5 = 25. */
	expected = atomic_load(&value);
	do {
		desired = expected + 5;
		exchanged = atomic_compare_exchange_weak(&value, &expected, desired);
	} while (!exchanged);
	C17_CHECK(atomic_load(&value) == 25);

	/* 7.17.2.2p2: atomic_init initializes an atomic object to the value. */
	atomic_init(&value, 13);
	C17_CHECK(atomic_load(&value) == 13);

	/* 7.17.7.1 to 7.17.7.4: the operations also work on the atomic boolean type. */
	atomic_init(&flag, 0);
	atomic_store(&flag, 1);
	C17_CHECK(atomic_load(&flag) == 1);
	exchanged = atomic_exchange(&flag, 0);
	C17_CHECK(exchanged == 1);
	C17_CHECK(atomic_load(&flag) == 0);

	/* 7.17.7.1 and 7.17.7.2: an atomic structure is stored and loaded whole. */
	stored_pair.left = 3;
	stored_pair.right = 4;
	atomic_init(&shared_pair, stored_pair);
	loaded_pair = atomic_load(&shared_pair);
	C17_CHECK(loaded_pair.left == 3);
	C17_CHECK(loaded_pair.right == 4);
	stored_pair.left = 5;
	stored_pair.right = 6;
	atomic_store(&shared_pair, stored_pair);
	loaded_pair = atomic_load(&shared_pair);
	C17_CHECK(loaded_pair.left == 5);
	C17_CHECK(loaded_pair.right == 6);

	/* 7.17.7.1p2: the value stored is converted to the type of the object, so a store of a plain int works. */
	stored = 77;
	atomic_store(&value, stored);
	C17_CHECK(atomic_load(&value) == 77);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the fetch operations and their results on several integer types. */
static void
check_fetch_operations(void)
{
	atomic_int value;
	atomic_int wrapping;
	atomic_uint unsigned_value;
	atomic_uchar byte_value;
	atomic_schar signed_byte;
	atomic_llong wide_value;
	atomic_size_t size_value;
	int old_value;
	unsigned int old_unsigned;
	unsigned char old_byte;
	signed char old_signed_byte;
	long long old_wide;
	size_t old_size;

	/* 7.17.7.5p4: each fetch operation returns the value from before and leaves the result of the computation: 25 + 5. */
	atomic_init(&value, 25);
	old_value = atomic_fetch_add(&value, 5);
	C17_CHECK(old_value == 25);
	C17_CHECK(atomic_load(&value) == 30);

	/* 30 - 10 = 20. */
	old_value = atomic_fetch_sub(&value, 10);
	C17_CHECK(old_value == 30);
	C17_CHECK(atomic_load(&value) == 20);

	/* 20 | 15 = 10100 | 01111 = 11111 = 31. */
	old_value = atomic_fetch_or(&value, 15);
	C17_CHECK(old_value == 20);
	C17_CHECK(atomic_load(&value) == 31);

	/* 31 ^ 5 = 11111 ^ 00101 = 11010 = 26. */
	old_value = atomic_fetch_xor(&value, 5);
	C17_CHECK(old_value == 31);
	C17_CHECK(atomic_load(&value) == 26);

	/* 26 & 14 = 11010 & 01110 = 01010 = 10. */
	old_value = atomic_fetch_and(&value, 14);
	C17_CHECK(old_value == 26);
	C17_CHECK(atomic_load(&value) == 10);

	/* 7.17.7.5p3: for signed integer types the arithmetic wraps around silently in two's complement. */
	atomic_init(&wrapping, INT_MAX);
	old_value = atomic_fetch_add(&wrapping, 1);
	C17_CHECK(old_value == INT_MAX);
	C17_CHECK(atomic_load(&wrapping) == INT_MIN);
	atomic_init(&signed_byte, SCHAR_MAX);
	old_signed_byte = atomic_fetch_add(&signed_byte, 1);
	C17_CHECK(old_signed_byte == SCHAR_MAX);
	C17_CHECK(atomic_load(&signed_byte) == SCHAR_MIN);

	/* 6.2.5p9: an unsigned type reduces the result modulo one more than its maximum: 0 - 1 = UINT_MAX. */
	atomic_init(&unsigned_value, 0U);
	old_unsigned = atomic_fetch_sub(&unsigned_value, 1U);
	C17_CHECK(old_unsigned == 0U);
	C17_CHECK(atomic_load(&unsigned_value) == UINT_MAX);

	/* 6.2.5p9: the same for an unsigned char: 250 + 10 = 260, which is 260 - 256 = 4. */
	atomic_init(&byte_value, 250);
	old_byte = atomic_fetch_add(&byte_value, 10);
	C17_CHECK(old_byte == 250);
	C17_CHECK(atomic_load(&byte_value) == 4);

	/* 7.17.7.5p1: the operations apply to every atomic integer type, wide ones included: 2^40 + 5. */
	atomic_init(&wide_value, 1LL << 40);
	old_wide = atomic_fetch_add(&wide_value, 5);
	C17_CHECK(old_wide == (1LL << 40));
	C17_CHECK(atomic_load(&wide_value) == (1LL << 40) + 5);

	/* 7.17.7.5p1: and the unsigned size type: 3 + 4. */
	atomic_init(&size_value, 3);
	old_size = atomic_fetch_add(&size_value, 4);
	C17_CHECK(old_size == 3);
	C17_CHECK(atomic_load(&size_value) == 7);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the operations that take an explicit memory order. */
static void
check_explicit_orders(void)
{
	atomic_int value;
	int old_value;
	int expected;
	int exchanged;
	memory_order orders[6];
	int first;
	int second;

	/* 7.17.3p1: the six enumeration constants of memory_order are all different. */
	orders[0] = memory_order_relaxed;
	orders[1] = memory_order_consume;
	orders[2] = memory_order_acquire;
	orders[3] = memory_order_release;
	orders[4] = memory_order_acq_rel;
	orders[5] = memory_order_seq_cst;
	for (first = 0; first < 6; first++) {
		for (second = first + 1; second < 6; second++) {
			C17_CHECK(orders[first] != orders[second]);
		}
	}

	/* 7.17.7.1p2 and 7.17.7.2p2: a release store and an acquire load are allowed, and carry the value. */
	atomic_init(&value, 0);
	atomic_store_explicit(&value, 1, memory_order_release);
	C17_CHECK(atomic_load_explicit(&value, memory_order_acquire) == 1);
	C17_CHECK(atomic_load_explicit(&value, memory_order_relaxed) == 1);
	C17_CHECK(atomic_load_explicit(&value, memory_order_seq_cst) == 1);

	/* 7.17.7.3p3: an exchange with an acquire-release order returns the old value. */
	old_value = atomic_exchange_explicit(&value, 2, memory_order_acq_rel);
	C17_CHECK(old_value == 1);

	/* 7.17.7.4p2: the failure order is no stronger than the success order and is not release nor acquire-release. */
	expected = 2;
	exchanged = atomic_compare_exchange_strong_explicit(&value, &expected, 3, memory_order_acq_rel, memory_order_acquire);
	C17_CHECK(exchanged == 1);
	C17_CHECK(atomic_load(&value) == 3);
	expected = 2;
	exchanged = atomic_compare_exchange_strong_explicit(&value, &expected, 4, memory_order_seq_cst, memory_order_relaxed);
	C17_CHECK(exchanged == 0);
	C17_CHECK(expected == 3);
	expected = 3;
	do {
		exchanged = atomic_compare_exchange_weak_explicit(&value, &expected, 5, memory_order_release, memory_order_relaxed);
	} while (!exchanged);
	C17_CHECK(atomic_load(&value) == 5);

	/* 7.17.7.5p2: the fetch operations take an explicit order as well. */
	old_value = atomic_fetch_add_explicit(&value, 1, memory_order_relaxed);
	C17_CHECK(old_value == 5);
	old_value = atomic_fetch_sub_explicit(&value, 2, memory_order_acquire);
	C17_CHECK(old_value == 6);
	old_value = atomic_fetch_or_explicit(&value, 8, memory_order_release);
	C17_CHECK(old_value == 4);
	old_value = atomic_fetch_xor_explicit(&value, 1, memory_order_acq_rel);
	C17_CHECK(old_value == 12);
	old_value = atomic_fetch_and_explicit(&value, 6, memory_order_seq_cst);
	C17_CHECK(old_value == 13);
	C17_CHECK(atomic_load(&value) == 4);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the operators applied to atomic objects of integer and pointer types, and the whole-object operations on a floating one. */
static void
check_operators(void)
{
	_Atomic int number;
	_Atomic double real;
	_Atomic(int *) cursor;
	int array[4] = { 10, 20, 30, 40 };
	int result;
	int *old_cursor;
	int *new_cursor;
	double old_real;
	double expected_real;
	int exchanged;

	/* 6.5.16.1p2: assignment stores into the atomic object; 6.5.16.2p3: the compound assignments update it. */
	number = 5;
	C17_CHECK(number == 5);
	number += 3;
	C17_CHECK(number == 8);
	number *= 2;
	C17_CHECK(number == 16);

	/* 6.5.2.4p2: the postfix operators yield the old value and update the object. */
	result = number--;
	C17_CHECK(result == 16);
	C17_CHECK(number == 15);
	result = number++;
	C17_CHECK(result == 15);
	C17_CHECK(number == 16);

	/* 6.5.3.1p2: the prefix operators yield the new value. */
	result = ++number;
	C17_CHECK(result == 17);
	C17_CHECK(number == 17);
	result = --number;
	C17_CHECK(result == 16);
	C17_CHECK(number == 16);

	/* 6.5.16.2p3: the other compound assignments: 16 - 6 = 10, 10 | 5 = 15, 15 & 12 = 12, 12 ^ 5 = 9. */
	number -= 6;
	C17_CHECK(number == 10);
	number |= 5;
	C17_CHECK(number == 15);
	number &= 12;
	C17_CHECK(number == 12);
	number ^= 5;
	C17_CHECK(number == 9);

	/* 6.5.16.2p3: 9 << 2 = 36, 36 >> 1 = 18, 18 % 5 = 3, 3 / 2 = 1. */
	number <<= 2;
	C17_CHECK(number == 36);
	number >>= 1;
	C17_CHECK(number == 18);
	number %= 5;
	C17_CHECK(number == 3);
	number /= 2;
	C17_CHECK(number == 1);

	/* 6.5.16p3: the value of a compound assignment is the value of the object after the assignment. */
	result = (number += 10);
	C17_CHECK(result == 11);
	C17_CHECK(number == 11);

	/* 6.3.2.1p2: using the object in an expression reads its value. */
	result = number + 1;
	C17_CHECK(result == 12);

	/* 6.5.16.1p2 and 7.17.7: an atomic floating object is stored and loaded as a whole; the values are exact in binary. */
	real = 1.5;
	C17_CHECK(real == 1.5);
	atomic_store(&real, 3.25);
	C17_CHECK(atomic_load(&real) == 3.25);
	old_real = atomic_exchange(&real, 0.5);
	C17_CHECK(old_real == 3.25);
	expected_real = 0.5;
	exchanged = atomic_compare_exchange_strong(&real, &expected_real, 6.5);
	C17_CHECK(exchanged == 1);
	C17_CHECK(atomic_load(&real) == 6.5);

	/* 6.5.2.4p2 and 6.5.3.1p2: the increment and decrement operators move an atomic pointer by whole elements. */
	cursor = array;
	C17_CHECK(*cursor == 10);
	old_cursor = cursor++;
	C17_CHECK(*old_cursor == 10);
	C17_CHECK(*cursor == 20);
	++cursor;
	C17_CHECK(*cursor == 30);
	new_cursor = --cursor;
	C17_CHECK(*new_cursor == 20);
	C17_CHECK(*cursor == 20);
	atomic_store(&cursor, array + 3);
	C17_CHECK(*cursor == 40);
	C17_CHECK(atomic_load(&cursor) == &array[3]);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Checks the atomic flag, the fences, the initialization and the lock-free query. */
static void
check_flag_fence_and_query(void)
{
	atomic_flag flag = ATOMIC_FLAG_INIT;
	atomic_int value;
	int was_set;
	int lock_free;
	int again;
	int kept;

	/* 7.17.8p4 and 7.17.8.1p3: a flag that starts clear reports false the first time it is set, then true. */
	was_set = atomic_flag_test_and_set(&flag);
	C17_CHECK(was_set == 0);
	was_set = atomic_flag_test_and_set(&flag);
	C17_CHECK(was_set == 1);

	/* 7.17.8.2p2: clearing puts the flag back to clear, so the next set reports false again. */
	atomic_flag_clear(&flag);
	was_set = atomic_flag_test_and_set_explicit(&flag, memory_order_acquire);
	C17_CHECK(was_set == 0);
	atomic_flag_clear_explicit(&flag, memory_order_release);
	was_set = atomic_flag_test_and_set_explicit(&flag, memory_order_seq_cst);
	C17_CHECK(was_set == 0);

	/* 7.17.4.1 and 7.17.4.2: the fences take every order and leave the objects as they were. */
	atomic_init(&value, 31);
	atomic_thread_fence(memory_order_relaxed);
	atomic_thread_fence(memory_order_acquire);
	atomic_thread_fence(memory_order_release);
	atomic_thread_fence(memory_order_acq_rel);
	atomic_thread_fence(memory_order_seq_cst);
	atomic_signal_fence(memory_order_acquire);
	atomic_signal_fence(memory_order_release);
	atomic_signal_fence(memory_order_seq_cst);
	C17_CHECK(atomic_load(&value) == 31);

	/* 7.17.3.1: the macro kill_dependency yields the value of its argument. */
	kept = kill_dependency(atomic_load(&value));
	C17_CHECK(kept == 31);

	/* 7.17.1p3: the lock-free macros are usable in a conditional directive. */
	C17_CHECK(LOCK_FREE_MACROS_USABLE == 1);

	/* 7.17.5p1: every lock-free macro is 0, 1 or 2. */
	C17_CHECK(ATOMIC_BOOL_LOCK_FREE >= 0 && ATOMIC_BOOL_LOCK_FREE <= 2);
	C17_CHECK(ATOMIC_CHAR_LOCK_FREE >= 0 && ATOMIC_CHAR_LOCK_FREE <= 2);
	C17_CHECK(ATOMIC_CHAR16_T_LOCK_FREE >= 0 && ATOMIC_CHAR16_T_LOCK_FREE <= 2);
	C17_CHECK(ATOMIC_CHAR32_T_LOCK_FREE >= 0 && ATOMIC_CHAR32_T_LOCK_FREE <= 2);
	C17_CHECK(ATOMIC_WCHAR_T_LOCK_FREE >= 0 && ATOMIC_WCHAR_T_LOCK_FREE <= 2);
	C17_CHECK(ATOMIC_SHORT_LOCK_FREE >= 0 && ATOMIC_SHORT_LOCK_FREE <= 2);
	C17_CHECK(ATOMIC_INT_LOCK_FREE >= 0 && ATOMIC_INT_LOCK_FREE <= 2);
	C17_CHECK(ATOMIC_LONG_LOCK_FREE >= 0 && ATOMIC_LONG_LOCK_FREE <= 2);
	C17_CHECK(ATOMIC_LLONG_LOCK_FREE >= 0 && ATOMIC_LLONG_LOCK_FREE <= 2);
	C17_CHECK(ATOMIC_POINTER_LOCK_FREE >= 0 && ATOMIC_POINTER_LOCK_FREE <= 2);

	/* 7.17.5.1p3: the query is consistent for one type, and agrees with the macro when the macro is 0 or 2. */
	lock_free = atomic_is_lock_free(&value);
	again = atomic_is_lock_free(&value);
	C17_CHECK(lock_free == again);
#if ATOMIC_INT_LOCK_FREE == 2
	C17_CHECK(lock_free != 0);
#elif ATOMIC_INT_LOCK_FREE == 0
	C17_CHECK(lock_free == 0);
#endif

	/* 7.17.5p1 (implementation-defined): the types of one, two, four and eight bytes are lock-free where the target has the instructions. */
	C17_CHECK(ATOMIC_BOOL_LOCK_FREE == LOCK_FREE_NARROW);
	C17_CHECK(ATOMIC_CHAR_LOCK_FREE == LOCK_FREE_NARROW);
	C17_CHECK(ATOMIC_SHORT_LOCK_FREE == LOCK_FREE_NARROW);
	C17_CHECK(ATOMIC_INT_LOCK_FREE == LOCK_FREE_NARROW);
	C17_CHECK(ATOMIC_LONG_LOCK_FREE == LOCK_FREE_NARROW);
	C17_CHECK(ATOMIC_LLONG_LOCK_FREE == LOCK_FREE_LLONG);
	C17_CHECK(ATOMIC_POINTER_LOCK_FREE == LOCK_FREE_NARROW);

	/* Records that this group of checks ran. */
	groups_run++;
}

/* Adds to the counters in each new thread. */
static int
thread_start(
	void *argument)
{
	int *identifier;
	int round;
	int expected;
	int desired;
	int was_set;

	/* Takes the identifier this thread returns. */
	identifier = argument;

	/* 7.17.7.5p4: each atomic_fetch_add adds one to the shared counter without losing another thread's addition. */
	for (round = 0; round < FETCH_ROUNDS; round++) {
		atomic_fetch_add(&fetch_counter, 1);
	}

	/* 7.17.7.4p5: a compare-and-exchange loop adds one; a failed attempt reloads the value and tries again. */
	for (round = 0; round < CAS_ROUNDS; round++) {
		expected = atomic_load(&cas_counter);
		desired = expected + 1;
		was_set = atomic_compare_exchange_weak(&cas_counter, &expected, desired);
		while (!was_set) {
			desired = expected + 1;
			was_set = atomic_compare_exchange_weak(&cas_counter, &expected, desired);
		}
	}

	/* 6.5.2.4p2: the increment operator of an atomic object is one atomic read-modify-write operation. */
	for (round = 0; round < OPERATOR_ROUNDS; round++) {
		operator_counter++;
	}

	/* 7.17.8.1p2: the spin lock built on the flag keeps one thread at a time in the update of the plain counter. */
	for (round = 0; round < GUARDED_ROUNDS; round++) {
		was_set = atomic_flag_test_and_set_explicit(&spin_lock, memory_order_acquire);
		while (was_set) {
			thrd_yield();
			was_set = atomic_flag_test_and_set_explicit(&spin_lock, memory_order_acquire);
		}

		guarded_counter++;

		atomic_flag_clear_explicit(&spin_lock, memory_order_release);
	}

	/* Ends the thread with its identifier as the result. */
	return *identifier;
}

/* Checks that two threads that update the same objects lose no update. */
static void
check_two_threads(void)
{
	thrd_t threads[2];
	int identifiers[2];
	int results[2];
	int started;
	int joined;
	int index;

	/* Starts two threads that run the same updates. */
	for (index = 0; index < 2; index++) {
		identifiers[index] = index + 1;
		started = thrd_create(&threads[index], thread_start, &identifiers[index]);
		C17_CHECK(started == thrd_success);
	}

	/* Waits for both threads to end and takes their results. */
	for (index = 0; index < 2; index++) {
		results[index] = -1;
		joined = thrd_join(threads[index], &results[index]);
		C17_CHECK(joined == thrd_success);
	}

	/* The threads ended with their identifiers. */
	C17_CHECK(results[0] == 1);
	C17_CHECK(results[1] == 2);

	/* 7.17.7.5p4: two threads of 100000 additions each make 200000, with no lost update. */
	C17_CHECK(atomic_load(&fetch_counter) == 2 * FETCH_ROUNDS);

	/* 7.17.7.4p3: two threads of 50000 compare-and-exchange additions each make 100000. */
	C17_CHECK(atomic_load(&cas_counter) == 2 * CAS_ROUNDS);

	/* 6.5.2.4p2: two threads of 50000 increments each make 100000. */
	C17_CHECK(atomic_load(&operator_counter) == 2 * OPERATOR_ROUNDS);

	/* 7.17.8.1p3: two threads of 20000 guarded additions each make 40000. */
	C17_CHECK(guarded_counter == 2 * GUARDED_ROUNDS);

	/* Records that this group of checks ran. */
	groups_run++;
}
