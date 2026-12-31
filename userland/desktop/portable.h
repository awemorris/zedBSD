/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the C compilers do not spell alike.  The desktop's libraries are built
 * by clang and gcc (zedBSD, Linux, llvm-mingw) and by Microsoft's cl.exe
 * (Visual Studio); this header gives each thing the program needs one name.
 * The first compilers get their own attributes and builtins unchanged; cl.exe
 * gets the matching __declspec, the intrinsics of <intrin.h> or nothing where
 * the thing only helps a diagnostic.  The libraries of the base system that
 * the desktop programs and the ports of other systems build from the same
 * sources (libcrypto) include this header too.
 *
 * PORTABLE_MSVC is defined when the compiler is cl.exe itself.  clang-cl takes
 * the GNU spellings (it is clang), and a test may define PORTABLE_MSVC on the
 * command line to compile the cl.exe spellings with another compiler.
 *
 * The atomic operations act on ordinary variables, as the GNU __atomic_*_n
 * builtins do (cl.exe has no such builtins, and its <stdatomic.h> wants
 * _Atomic variables).  They take any integer type of 4 or 8 bytes, _Bool, or
 * an object pointer: the type of the result is the type the pointer points
 * to.  The order is one of PORTABLE_RELAXED, PORTABLE_ACQUIRE,
 * PORTABLE_RELEASE, PORTABLE_ACQ_REL and PORTABLE_SEQ_CST.  With cl.exe a
 * read-modify-write operation is always a full barrier, whatever order is
 * given.
 */

#ifndef KEILAND_PORTABLE_H
#define KEILAND_PORTABLE_H

#include <stddef.h>
#include <stdint.h>

#if !defined(PORTABLE_MSVC) && defined(_MSC_VER) && !defined(__clang__)
#define PORTABLE_MSVC 1
#endif

/*
 * Microsoft's C library (with cl.exe and with clang-cl) has no ssize_t, the
 * size of a count that may be negative (what read and write return).
 */
#ifdef _MSC_VER
#include <basetsd.h>
typedef SSIZE_T ssize_t;
#endif

#ifdef PORTABLE_MSVC

#include <intrin.h>
#include <setjmp.h>

/* A function that takes printf's format (the diagnostic only). */
#define PORTABLE_PRINTF(string, first)

/* A function that does not return; written before the declaration. */
#define PORTABLE_NORETURN	__declspec(noreturn)

/* A function that is not inlined, and one that always is; written before the declaration. */
#define PORTABLE_NOINLINE	__declspec(noinline)
#define PORTABLE_ALWAYS_INLINE	__forceinline

/* Written before a loop to be left as a plain loop: a short one, which vectorizing makes slower. */
#define PORTABLE_LOOP_PLAIN	__pragma(loop(no_vector))

/* A function that reads other frames' words, which a sanitizer would call out of bounds. */
#define PORTABLE_NO_SANITIZE_SCAN

/* A function that calls machine code the program wrote (a just-in-time compiler's). */
#define PORTABLE_NO_SANITIZE_FUNCTION

/* A variable each thread has its own of. */
#define PORTABLE_THREAD_LOCAL	__declspec(thread)

/* The address of the running function's frame (a marker of the stack, not a pointer to read through). */
#define PORTABLE_FRAME_ADDRESS()	_AddressOfReturnAddress()

/*
 * Writes the callee-saved registers into the running function's frame, so that
 * a value held only in a register is in memory a scan of the stack reads.  It
 * declares a variable of the frame: it is written as a statement of the
 * function's outermost block.
 */
#define PORTABLE_SPILL_REGISTERS()	jmp_buf portable_spilled_registers; (void)setjmp(portable_spilled_registers)

/*
 * Makes the instructions a program wrote into [begin, end) visible to
 * instruction fetch.  With cl.exe it only uses its arguments: a program for
 * Windows calls FlushInstructionCache in its operating-system layer, for which
 * this header would have to include <windows.h>.
 */
#define PORTABLE_CLEAR_CACHE(begin, end)	((void)(begin), (void)(end))

/* The zeros above the highest set bit of a 64-bit value that is not zero. */
static __inline int
portable_clzll(
	unsigned __int64 value)
{
	unsigned long index;
	unsigned char found;

	/* The upper half first, in two 32-bit scans that every target of cl.exe has. */
	found = _BitScanReverse(&index, (unsigned long)(value >> 32));
	if (found != 0)
		return 31 - (int)index;

	/* Else the highest set bit is in the lower half. */
	(void)_BitScanReverse(&index, (unsigned long)value);
	return 63 - (int)index;
}
#define PORTABLE_CLZLL(value)	portable_clzll(value)

#else

/*
 * A function that takes printf's format (the diagnostic only).  gcc for
 * Windows reads __printf__ as the format of Microsoft's old C library, which
 * has no %zu; the libraries it links with take the standard format.
 */
#if defined(__MINGW32__) && !defined(__clang__)
#define PORTABLE_PRINTF(string, first)	__attribute__((__format__(__gnu_printf__, string, first)))
#else
#define PORTABLE_PRINTF(string, first)	__attribute__((__format__(__printf__, string, first)))
#endif

/* A function that does not return; written before the declaration. */
#define PORTABLE_NORETURN	__attribute__((noreturn))

/* A function that is not inlined, and one that always is; written before the declaration. */
#define PORTABLE_NOINLINE	__attribute__((noinline))
#define PORTABLE_ALWAYS_INLINE	__inline __attribute__((always_inline))

/* Written before a loop to be left as a plain loop: a short one, which vectorizing makes slower (gcc keeps it). */
#if defined(__clang__)
#define PORTABLE_LOOP_PLAIN	_Pragma("clang loop vectorize(disable) unroll(disable)")
#else
#define PORTABLE_LOOP_PLAIN
#endif

/* A function that reads other frames' words, which a sanitizer would call out of bounds. */
#define PORTABLE_NO_SANITIZE_SCAN	__attribute__((no_sanitize_address)) __attribute__((no_sanitize("thread")))

/*
 * A function that calls machine code the program wrote (a just-in-time
 * compiler's): clang's check of a callee's type (-fsanitize=function) reads
 * the bytes before the callee, which such code does not have and which may be
 * no memory at all.  gcc has no such check and would warn of the name.
 */
#if defined(__clang__)
#define PORTABLE_NO_SANITIZE_FUNCTION	__attribute__((no_sanitize("function")))
#else
#define PORTABLE_NO_SANITIZE_FUNCTION
#endif

/* A variable each thread has its own of. */
#define PORTABLE_THREAD_LOCAL	_Thread_local

/* The address of the running function's frame (a marker of the stack, not a pointer to read through). */
#define PORTABLE_FRAME_ADDRESS()	__builtin_frame_address(0)

/*
 * Writes the callee-saved registers into the running function's frame, so that
 * a value held only in a register is in memory a scan of the stack reads.
 */
#define PORTABLE_SPILL_REGISTERS()	__builtin_unwind_init()

/*
 * Makes the instructions a program wrote into [begin, end) visible to
 * instruction fetch (nothing on x86, the caches' maintenance elsewhere).
 */
#define PORTABLE_CLEAR_CACHE(begin, end)	__builtin___clear_cache((char *)(begin), (char *)(end))

/* The zeros above the highest set bit of a 64-bit value that is not zero. */
#define PORTABLE_CLZLL(value)	__builtin_clzll(value)

#endif

/*
 * The Microsoft x64 calling convention, named in a function's type: written
 * between the return type and the name (int PORTABLE_ABI_MS f(void);
 * int (PORTABLE_ABI_MS *p)(void)).  Not defined where the compiler cannot
 * name it.
 */
#ifdef PORTABLE_MSVC
#ifdef _M_X64
#define PORTABLE_ABI_MS	__cdecl
#endif
#else
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define PORTABLE_ABI_MS	__attribute__((ms_abi))
#endif
#endif

#ifndef PORTABLE_MSVC

/* The memory orders. */
#define PORTABLE_RELAXED	__ATOMIC_RELAXED
#define PORTABLE_ACQUIRE	__ATOMIC_ACQUIRE
#define PORTABLE_RELEASE	__ATOMIC_RELEASE
#define PORTABLE_ACQ_REL	__ATOMIC_ACQ_REL
#define PORTABLE_SEQ_CST	__ATOMIC_SEQ_CST

/* Keeps the compiler from moving memory accesses past it, against a signal handler on the same thread. */
#define portable_atomic_signal_fence(order)	__atomic_signal_fence(order)

#define portable_atomic_load(pointer, order)	__atomic_load_n(pointer, order)
#define portable_atomic_store(pointer, value, order)	__atomic_store_n(pointer, value, order)
#define portable_atomic_exchange(pointer, value, order)	__atomic_exchange_n(pointer, value, order)
#define portable_atomic_fetch_add(pointer, value, order)	__atomic_fetch_add(pointer, value, order)
#define portable_atomic_fetch_sub(pointer, value, order)	__atomic_fetch_sub(pointer, value, order)
#define portable_atomic_add_fetch(pointer, value, order)	__atomic_add_fetch(pointer, value, order)
#define portable_atomic_sub_fetch(pointer, value, order)	__atomic_sub_fetch(pointer, value, order)
#define portable_atomic_compare_exchange(pointer, expected, desired, weak, success, failure) \
	__atomic_compare_exchange_n(pointer, expected, desired, weak, success, failure)

#else

/* The memory orders (the numbers of the C11 standard's memory_order). */
#define PORTABLE_RELAXED	0
#define PORTABLE_ACQUIRE	2
#define PORTABLE_RELEASE	3
#define PORTABLE_ACQ_REL	4
#define PORTABLE_SEQ_CST	5

#ifndef _WIN64
#error the atomic operations of cl.exe are written for a 64-bit target
#endif

#if defined(_M_ARM64) || defined(_M_ARM64EC)
/* ARM64 reorders loads and stores: a barrier of the inner shareable domain (_ARM64_BARRIER_ISH). */
#define PORTABLE_BARRIER()	__dmb(0xB)
#else
/* x64 keeps the order of loads and of stores: only the compiler must not move them. */
#define PORTABLE_BARRIER()	_ReadWriteBarrier()
#endif

/* Keeps the compiler from moving memory accesses past it, against a signal handler on the same thread. */
#define portable_atomic_signal_fence(order)	_ReadWriteBarrier()

/*
 * The operations on a 4-byte word (long) and on an 8-byte word (__int64).  A
 * load or a store of an aligned word is atomic on both architectures; the
 * read-modify-write operations are the interlocked intrinsics, which are full
 * barriers.
 */
static __forceinline long
portable_load32(const volatile void *pointer, int order)
{
	long value;

	value = (long)__iso_volatile_load32((const volatile int *)pointer);
	if (order != PORTABLE_RELAXED)
		PORTABLE_BARRIER();
	return value;
}

static __forceinline __int64
portable_load64(const volatile void *pointer, int order)
{
	__int64 value;

	value = __iso_volatile_load64((const volatile __int64 *)pointer);
	if (order != PORTABLE_RELAXED)
		PORTABLE_BARRIER();
	return value;
}

static __forceinline void
portable_store32(volatile void *pointer, long value, int order)
{
	if (order == PORTABLE_SEQ_CST) {
		(void)_InterlockedExchange((volatile long *)pointer, value);
		return;
	}
	if (order != PORTABLE_RELAXED)
		PORTABLE_BARRIER();
	__iso_volatile_store32((volatile int *)pointer, (int)value);
}

static __forceinline void
portable_store64(volatile void *pointer, __int64 value, int order)
{
	if (order == PORTABLE_SEQ_CST) {
		(void)_InterlockedExchange64((volatile __int64 *)pointer, value);
		return;
	}
	if (order != PORTABLE_RELAXED)
		PORTABLE_BARRIER();
	__iso_volatile_store64((volatile __int64 *)pointer, value);
}

static __forceinline long
portable_exchange32(volatile void *pointer, long value)
{
	return _InterlockedExchange((volatile long *)pointer, value);
}

static __forceinline __int64
portable_exchange64(volatile void *pointer, __int64 value)
{
	return _InterlockedExchange64((volatile __int64 *)pointer, value);
}

static __forceinline long
portable_add32(volatile void *pointer, long value)
{
	return _InterlockedExchangeAdd((volatile long *)pointer, value);
}

static __forceinline __int64
portable_add64(volatile void *pointer, __int64 value)
{
	return _InterlockedExchangeAdd64((volatile __int64 *)pointer, value);
}

/* Replaces what pointer points to by desired if it is *expected; otherwise puts what it is in *expected.  Returns whether it replaced. */
static __forceinline int
portable_swap32(volatile void *pointer, void *expected, long desired)
{
	long wanted;
	long found;

	wanted = *(long *)expected;
	found = _InterlockedCompareExchange((volatile long *)pointer, desired, wanted);
	if (found == wanted)
		return 1;
	*(long *)expected = found;
	return 0;
}

static __forceinline int
portable_swap64(volatile void *pointer, void *expected, __int64 desired)
{
	__int64 wanted;
	__int64 found;

	wanted = *(__int64 *)expected;
	found = _InterlockedCompareExchange64((volatile __int64 *)pointer, desired, wanted);
	if (found == wanted)
		return 1;
	*(__int64 *)expected = found;
	return 0;
}

/*
 * A value of any of the types below goes to the word of its size and back
 * through uintptr_t, which keeps the bits whatever the type's sign.
 */
#define PORTABLE_TO_WORD(word, value)	((word)(uintptr_t)(value))
#define PORTABLE_FROM_WORD(type, value)	((type)(uintptr_t)(value))

/*
 * The seven operations for one type: name is the suffix of the functions,
 * type the C type, bits the width of the word (32 or 64) and word its type.
 */
#define PORTABLE_ATOMIC_TYPE(name, type, bits, word) \
	static __forceinline type \
	portable_load_##name(const volatile void *pointer, int order) \
	{ \
		return PORTABLE_FROM_WORD(type, portable_load##bits(pointer, order)); \
	} \
	static __forceinline void \
	portable_store_##name(volatile void *pointer, type value, int order) \
	{ \
		portable_store##bits(pointer, PORTABLE_TO_WORD(word, value), order); \
	} \
	static __forceinline type \
	portable_exchange_##name(volatile void *pointer, type value, int order) \
	{ \
		(void)order; \
		return PORTABLE_FROM_WORD(type, portable_exchange##bits(pointer, PORTABLE_TO_WORD(word, value))); \
	} \
	static __forceinline type \
	portable_fetch_add_##name(volatile void *pointer, type value, int order) \
	{ \
		(void)order; \
		return PORTABLE_FROM_WORD(type, portable_add##bits(pointer, PORTABLE_TO_WORD(word, value))); \
	} \
	static __forceinline type \
	portable_fetch_sub_##name(volatile void *pointer, type value, int order) \
	{ \
		(void)order; \
		return PORTABLE_FROM_WORD(type, portable_add##bits(pointer, PORTABLE_TO_WORD(word, 0U - (uintptr_t)value))); \
	} \
	static __forceinline type \
	portable_add_fetch_##name(volatile void *pointer, type value, int order) \
	{ \
		word before; \
		(void)order; \
		before = portable_add##bits(pointer, PORTABLE_TO_WORD(word, value)); \
		return PORTABLE_FROM_WORD(type, (uintptr_t)before + (uintptr_t)value); \
	} \
	static __forceinline type \
	portable_sub_fetch_##name(volatile void *pointer, type value, int order) \
	{ \
		word before; \
		(void)order; \
		before = portable_add##bits(pointer, PORTABLE_TO_WORD(word, 0U - (uintptr_t)value)); \
		return PORTABLE_FROM_WORD(type, (uintptr_t)before - (uintptr_t)value); \
	} \
	static __forceinline int \
	portable_swap_##name(volatile void *pointer, void *expected, type desired, int weak, int success, int failure) \
	{ \
		(void)weak; \
		(void)success; \
		(void)failure; \
		return portable_swap##bits(pointer, expected, PORTABLE_TO_WORD(word, desired)); \
	}

PORTABLE_ATOMIC_TYPE(int, int, 32, long)
PORTABLE_ATOMIC_TYPE(uint, unsigned int, 32, long)
PORTABLE_ATOMIC_TYPE(long, long, 32, long)
PORTABLE_ATOMIC_TYPE(ulong, unsigned long, 32, long)
PORTABLE_ATOMIC_TYPE(llong, long long, 64, __int64)
PORTABLE_ATOMIC_TYPE(ullong, unsigned long long, 64, __int64)
PORTABLE_ATOMIC_TYPE(pointer, void *, 64, __int64)

#undef PORTABLE_ATOMIC_TYPE

/*
 * What is called for a type the operations are not written for (one of 1 or 2
 * bytes, or a floating one): it is declared, never defined, and takes no
 * arguments, so a use fails to compile.
 */
extern void portable_atomic_type_unsupported(void);

/*
 * _Generic picks the function by the type the pointer points to (the
 * comma makes it a value, so that a const or a volatile object is chosen as
 * its plain type), and the call follows.  A pointer to any other object type
 * is the default.
 */
#define PORTABLE_SELECT(pointer, kind) \
	_Generic(((void)0, *(pointer)), \
		int: portable_##kind##_int, \
		unsigned int: portable_##kind##_uint, \
		long: portable_##kind##_long, \
		unsigned long: portable_##kind##_ulong, \
		long long: portable_##kind##_llong, \
		unsigned long long: portable_##kind##_ullong, \
		_Bool: portable_atomic_type_unsupported, \
		char: portable_atomic_type_unsupported, \
		signed char: portable_atomic_type_unsupported, \
		unsigned char: portable_atomic_type_unsupported, \
		short: portable_atomic_type_unsupported, \
		unsigned short: portable_atomic_type_unsupported, \
		float: portable_atomic_type_unsupported, \
		double: portable_atomic_type_unsupported, \
		default: portable_##kind##_pointer)

#define portable_atomic_load(pointer, order)	PORTABLE_SELECT(pointer, load)(pointer, order)
#define portable_atomic_store(pointer, value, order)	PORTABLE_SELECT(pointer, store)(pointer, value, order)
#define portable_atomic_exchange(pointer, value, order)	PORTABLE_SELECT(pointer, exchange)(pointer, value, order)
#define portable_atomic_fetch_add(pointer, value, order)	PORTABLE_SELECT(pointer, fetch_add)(pointer, value, order)
#define portable_atomic_fetch_sub(pointer, value, order)	PORTABLE_SELECT(pointer, fetch_sub)(pointer, value, order)
#define portable_atomic_add_fetch(pointer, value, order)	PORTABLE_SELECT(pointer, add_fetch)(pointer, value, order)
#define portable_atomic_sub_fetch(pointer, value, order)	PORTABLE_SELECT(pointer, sub_fetch)(pointer, value, order)
#define portable_atomic_compare_exchange(pointer, expected, desired, weak, success, failure) \
	PORTABLE_SELECT(pointer, swap)(pointer, expected, desired, weak, success, failure)

#endif

/*
 * The vector operations of the code that uses the AES and carry-less
 * multiplication instructions of the x86-64 (AES-NI, PCLMULQDQ) and the
 * byte shuffle of SSSE3.  They are given only for a compiler that takes the
 * GNU spellings on an x86-64 target (PORTABLE_X86_VECTORS is then 1);
 * cl.exe has no such spelling here, and the code that needs them is not
 * compiled with it.  The builtins are the ones of clang and gcc, which are
 * not behind a header (the system headers of zedBSD's own build do not have
 * the intrinsic headers).
 *
 * portable_v128 holds two 64-bit integers or sixteen bytes; the operations
 * work on the type as the name says: 64-bit lanes (SHL64, SHR64), 32-bit
 * lanes (ADD32) and bytes (SHUFFLE).  A function that uses the AES, the
 * carry-less multiplication or the shuffle is written with
 * PORTABLE_X86_TARGET before its type, which lets the compiler use the
 * instructions in that function only; a function without it runs on any
 * x86-64 CPU.  The immediate of CLMUL is 0x00 (low halves), 0x11 (high
 * halves), 0x01 or 0x10 (one of each).  A byte of a shuffle mask with its
 * top bit set gives a zero byte, and any other gives the byte of the
 * operand it names (its low four bits).
 */
#if !defined(PORTABLE_MSVC) && defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))

#define PORTABLE_X86_VECTORS	1

/* A function that may use the instructions of AES-NI, PCLMULQDQ and SSSE3; written before the type of the function. */
#define PORTABLE_X86_TARGET	__attribute__((__target__("aes,pclmul,ssse3")))

/* A vector of 128 bits, and its views as bytes, as 64-bit lanes and as 32-bit lanes. */
__extension__ typedef long long portable_v128 __attribute__((__vector_size__(16)));
typedef char portable_v128_bytes __attribute__((__vector_size__(16)));
__extension__ typedef unsigned long long portable_v128_u64 __attribute__((__vector_size__(16)));
typedef unsigned int portable_v128_u32 __attribute__((__vector_size__(16)));

/* The bit operations on all 128 bits. */
#define PORTABLE_V128_XOR(a, b)		((a) ^ (b))
#define PORTABLE_V128_AND(a, b)		((a) & (b))

/* The shifts of each 64-bit lane by a number of bits below 64, and the sum of each 32-bit lane (no carry from one lane to the next). */
#define PORTABLE_V128_SHL64(a, bits)	((portable_v128)((portable_v128_u64)(a) << (bits)))
#define PORTABLE_V128_SHR64(a, bits)	((portable_v128)((portable_v128_u64)(a) >> (bits)))
#define PORTABLE_V128_ADD32(a, b)	((portable_v128)((portable_v128_u32)(a) + (portable_v128_u32)(b)))

/* The bytes of a, chosen by the bytes of mask (PSHUFB). */
#define PORTABLE_V128_SHUFFLE(a, mask) \
	((portable_v128)__builtin_ia32_pshufb128((portable_v128_bytes)(a), (portable_v128_bytes)(mask)))

/* One round of the cipher and of the inverse cipher, the last round of each, and InvMixColumns of a round key (AESENC, AESENCLAST, AESDEC, AESDECLAST, AESIMC). */
#define PORTABLE_X86_AESENC(a, key)	__builtin_ia32_aesenc128((a), (key))
#define PORTABLE_X86_AESENCLAST(a, key)	__builtin_ia32_aesenclast128((a), (key))
#define PORTABLE_X86_AESDEC(a, key)	__builtin_ia32_aesdec128((a), (key))
#define PORTABLE_X86_AESDECLAST(a, key)	__builtin_ia32_aesdeclast128((a), (key))
#define PORTABLE_X86_AESIMC(a)		__builtin_ia32_aesimc128(a)

/* The 128-bit carry-less product of two 64-bit lanes, chosen by the immediate (PCLMULQDQ). */
#define PORTABLE_X86_CLMUL(a, b, immediate)	__builtin_ia32_pclmulqdq128((a), (b), (immediate))

#endif

#endif
