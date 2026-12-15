/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * XXX:
 *  - Describe what this is for.
 *  - Move this file under include/libc/
 */

#ifndef LIBC_ATOMIC_COMPILER_H
#define LIBC_ATOMIC_COMPILER_H

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__ZEDBSD_CC__)

/*
 * The zedBSD C compiler does the atomic operations on an object of 1, 2, 4
 * or 8 bytes with the processor's atomic instructions, or through the C
 * library when the processor has none for that size.  On the targets whose
 * answer depends on the processor (i386, ppc32, ppc64 and m68k) the compiler
 * predefines __ZCC_ATOMIC_*_LOCK_FREE: 2 when the type is always lock-free,
 * 1 when it is lock-free only for some objects or goes through the library
 * (C17 7.17.1p2).  On the other targets every standard integer type and the
 * pointers are always lock-free.  Each value stays a #if expression, as
 * 7.17.1 requires.
 */
#if defined(__ZCC_ATOMIC_BOOL_LOCK_FREE)
#define __KERN_ATOMIC_BOOL_LOCK_FREE	__ZCC_ATOMIC_BOOL_LOCK_FREE
#else
#define __KERN_ATOMIC_BOOL_LOCK_FREE	2
#endif
#if defined(__ZCC_ATOMIC_CHAR_LOCK_FREE)
#define __KERN_ATOMIC_CHAR_LOCK_FREE	__ZCC_ATOMIC_CHAR_LOCK_FREE
#else
#define __KERN_ATOMIC_CHAR_LOCK_FREE	2
#endif
#if defined(__ZCC_ATOMIC_CHAR16_T_LOCK_FREE)
#define __KERN_ATOMIC_CHAR16_T_LOCK_FREE	__ZCC_ATOMIC_CHAR16_T_LOCK_FREE
#else
#define __KERN_ATOMIC_CHAR16_T_LOCK_FREE	(__SIZEOF_SHORT__ <= 8 ? 2 : 0)
#endif
#if defined(__ZCC_ATOMIC_CHAR32_T_LOCK_FREE)
#define __KERN_ATOMIC_CHAR32_T_LOCK_FREE	__ZCC_ATOMIC_CHAR32_T_LOCK_FREE
#else
#define __KERN_ATOMIC_CHAR32_T_LOCK_FREE	(__SIZEOF_INT__ <= 8 ? 2 : 0)
#endif
#if defined(__ZCC_ATOMIC_WCHAR_T_LOCK_FREE)
#define __KERN_ATOMIC_WCHAR_T_LOCK_FREE	__ZCC_ATOMIC_WCHAR_T_LOCK_FREE
#else
#define __KERN_ATOMIC_WCHAR_T_LOCK_FREE	(__SIZEOF_WCHAR_T__ <= 8 ? 2 : 0)
#endif
#if defined(__ZCC_ATOMIC_SHORT_LOCK_FREE)
#define __KERN_ATOMIC_SHORT_LOCK_FREE	__ZCC_ATOMIC_SHORT_LOCK_FREE
#else
#define __KERN_ATOMIC_SHORT_LOCK_FREE	(__SIZEOF_SHORT__ <= 8 ? 2 : 0)
#endif
#if defined(__ZCC_ATOMIC_INT_LOCK_FREE)
#define __KERN_ATOMIC_INT_LOCK_FREE	__ZCC_ATOMIC_INT_LOCK_FREE
#else
#define __KERN_ATOMIC_INT_LOCK_FREE	(__SIZEOF_INT__ <= 8 ? 2 : 0)
#endif
#if defined(__ZCC_ATOMIC_LONG_LOCK_FREE)
#define __KERN_ATOMIC_LONG_LOCK_FREE	__ZCC_ATOMIC_LONG_LOCK_FREE
#else
#define __KERN_ATOMIC_LONG_LOCK_FREE	(__SIZEOF_LONG__ <= 8 ? 2 : 0)
#endif
#if defined(__ZCC_ATOMIC_LLONG_LOCK_FREE)
#define __KERN_ATOMIC_LLONG_LOCK_FREE	__ZCC_ATOMIC_LLONG_LOCK_FREE
#else
#define __KERN_ATOMIC_LLONG_LOCK_FREE	(__SIZEOF_LONG_LONG__ <= 8 ? 2 : 0)
#endif
#if defined(__ZCC_ATOMIC_POINTER_LOCK_FREE)
#define __KERN_ATOMIC_POINTER_LOCK_FREE	__ZCC_ATOMIC_POINTER_LOCK_FREE
#else
#define __KERN_ATOMIC_POINTER_LOCK_FREE	(__SIZEOF_POINTER__ <= 8 ? 2 : 0)
#endif

/*
 * The compiler's atomic builtins take the memory orders as the integers 0
 * to 5, in the order C17 7.17.3 lists them.
 */
#define __KERN_MEMORY_ORDER_RELAXED		0
#define __KERN_MEMORY_ORDER_CONSUME		1
#define __KERN_MEMORY_ORDER_ACQUIRE		2
#define __KERN_MEMORY_ORDER_RELEASE		3
#define __KERN_MEMORY_ORDER_ACQ_REL		4
#define __KERN_MEMORY_ORDER_SEQ_CST		5

/*
 * The compiler's builtins act on an _Atomic-qualified object as well as on
 * a plain one, and call the C library for an object whose size is not
 * lock-free.  The weak compare-exchange never fails spuriously, which C17
 * 7.17.7.4 allows but does not require.
 */
#define __kern_atomic_store(object, desired, order) \
	__zcc_atomic_store((object), (desired), (order))

#define __kern_atomic_load(object, order) \
	__zcc_atomic_load((object), (order))

#define __kern_atomic_exchange(object, desired, order) \
	__zcc_atomic_exchange((object), (desired), (order))

#define __kern_atomic_compare_exchange(object, expected, desired, weak, \
	success, failure) \
	((weak) \
	    ? __zcc_atomic_compare_exchange_weak((object), (expected), \
		  (desired), (success), (failure)) \
	    : __zcc_atomic_compare_exchange_strong((object), (expected), \
		  (desired), (success), (failure)))

#define __kern_atomic_is_lock_free(object) \
	__zcc_atomic_is_lock_free(sizeof(*(object)))
#define __kern_atomic_thread_fence(order)			__zcc_atomic_thread_fence(order)
#define __kern_atomic_signal_fence(order)			__zcc_atomic_signal_fence(order)
#define __kern_atomic_fetch_add(object, operand, order)	__zcc_atomic_fetch_add((object), (operand), (order))
#define __kern_atomic_fetch_sub(object, operand, order)	__zcc_atomic_fetch_sub((object), (operand), (order))
#define __kern_atomic_fetch_or(object, operand, order)	__zcc_atomic_fetch_or((object), (operand), (order))
#define __kern_atomic_fetch_xor(object, operand, order)	__zcc_atomic_fetch_xor((object), (operand), (order))
#define __kern_atomic_fetch_and(object, operand, order)	__zcc_atomic_fetch_and((object), (operand), (order))
#define __kern_atomic_flag_test_and_set(object, order)	__zcc_atomic_exchange((object), 1, (order))
#define __kern_atomic_flag_clear(object, order)		__zcc_atomic_store((object), 0, (order))

#else

/*
 * XXX: Rename these __KERN_* to __LIBC_*
 */
/* Compiler-specific implementation details for the ISO C atomic facade. */
#define __KERN_ATOMIC_BOOL_LOCK_FREE		__GCC_ATOMIC_BOOL_LOCK_FREE
#define __KERN_ATOMIC_CHAR_LOCK_FREE		__GCC_ATOMIC_CHAR_LOCK_FREE
#define __KERN_ATOMIC_CHAR16_T_LOCK_FREE	__GCC_ATOMIC_CHAR16_T_LOCK_FREE
#define __KERN_ATOMIC_CHAR32_T_LOCK_FREE	__GCC_ATOMIC_CHAR32_T_LOCK_FREE
#define __KERN_ATOMIC_WCHAR_T_LOCK_FREE	__GCC_ATOMIC_WCHAR_T_LOCK_FREE
#define __KERN_ATOMIC_SHORT_LOCK_FREE		__GCC_ATOMIC_SHORT_LOCK_FREE
#define __KERN_ATOMIC_INT_LOCK_FREE		__GCC_ATOMIC_INT_LOCK_FREE
#define __KERN_ATOMIC_LONG_LOCK_FREE		__GCC_ATOMIC_LONG_LOCK_FREE
#define __KERN_ATOMIC_LLONG_LOCK_FREE		__GCC_ATOMIC_LLONG_LOCK_FREE
#define __KERN_ATOMIC_POINTER_LOCK_FREE	__GCC_ATOMIC_POINTER_LOCK_FREE

/*
 * XXX: Rename these __KERN_* to __LIBC_*
 */
#define __KERN_MEMORY_ORDER_RELAXED		__ATOMIC_RELAXED
#define __KERN_MEMORY_ORDER_CONSUME		__ATOMIC_CONSUME
#define __KERN_MEMORY_ORDER_ACQUIRE		__ATOMIC_ACQUIRE
#define __KERN_MEMORY_ORDER_RELEASE		__ATOMIC_RELEASE
#define __KERN_MEMORY_ORDER_ACQ_REL		__ATOMIC_ACQ_REL
#define __KERN_MEMORY_ORDER_SEQ_CST		__ATOMIC_SEQ_CST

/*
 * XXX: Rename these __KERN_* to __LIBC_*
 */

/*
 * The ISO C atomic operations act on _Atomic-qualified objects.  Clang refuses
 * such an object to the __atomic_* builtins, which describe a plain object
 * accessed atomically, and offers __c11_atomic_* for the qualified form
 * instead.  The two families are not interchangeable: using the former here
 * made every standard use of <stdatomic.h> fail to compile.
 */

#define __kern_atomic_store(object, desired, order) \
	__c11_atomic_store((object), (desired), (order))

#define __kern_atomic_load(object, order) \
	__c11_atomic_load((object), (order))

#define __kern_atomic_exchange(object, desired, order) \
	__c11_atomic_exchange((object), (desired), (order))

#define __kern_atomic_compare_exchange(object, expected, desired, weak, \
	success, failure) \
	((weak) \
	    ? __c11_atomic_compare_exchange_weak((object), (expected), \
		  (desired), (success), (failure)) \
	    : __c11_atomic_compare_exchange_strong((object), (expected), \
		  (desired), (success), (failure)))

#define __kern_atomic_is_lock_free(object) \
	__c11_atomic_is_lock_free(sizeof(*(object)))
#define __kern_atomic_thread_fence(order)			__c11_atomic_thread_fence(order)
#define __kern_atomic_signal_fence(order)			__c11_atomic_signal_fence(order)
#define __kern_atomic_fetch_add(object, operand, order)	__c11_atomic_fetch_add((object), (operand), (order))
#define __kern_atomic_fetch_sub(object, operand, order) 	__c11_atomic_fetch_sub((object), (operand), (order))
#define __kern_atomic_fetch_or(object, operand, order)	__c11_atomic_fetch_or((object), (operand), (order))
#define __kern_atomic_fetch_xor(object, operand, order)	__c11_atomic_fetch_xor((object), (operand), (order))
#define __kern_atomic_fetch_and(object, operand, order) 	__c11_atomic_fetch_and((object), (operand), (order))
#define __kern_atomic_flag_test_and_set(object, order) 	__c11_atomic_exchange((object), 1, (order))
#define __kern_atomic_flag_clear(object, order)		__c11_atomic_store((object), 0, (order))

#endif

#ifdef __cplusplus
}
#endif

#endif
