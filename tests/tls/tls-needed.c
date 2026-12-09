/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The library tls-variant needs at startup (DT_NEEDED): its thread-local
 * variables join the static TLS area.
 *
 * tls_needed_exported is reached by the executable itself, which the
 * linker turns into an initial-exec access with a TLS_TPREL64 relocation;
 * the others only through the library's own accessors, which the
 * compiler reaches with TLS descriptors.  tls_needed_pointer holds the
 * address of a global variable, so .tdata carries a relative relocation.
 */

/* The value every thread's tls_needed_exported starts with. */
#define TLS_NEEDED_EXPORTED_INITIAL	0x5a5a1234

/* The variable tls_needed_pointer points at in every new thread. */
int tls_needed_target = 99;

/* The variable the executable reads by itself. */
__thread int tls_needed_exported = TLS_NEEDED_EXPORTED_INITIAL;

/* An initialized variable. */
static __thread long long tls_needed_data = 0x0102030405060708LL;

/* A pointer in .tdata, which relocation fills in before any thread copies it. */
static __thread int *tls_needed_pointer = &tls_needed_target;

/*
 * A zero-filled block aligned beyond .tdata, so that a segment placed
 * after other data starts off its own alignment.
 */
static __thread unsigned char tls_needed_zero[100] __attribute__((aligned(64)));

static unsigned long opaque_address(const void *pointer);
int tls_needed_check(void);
void tls_needed_set(long long value);
long long tls_needed_get(void);

/*
 * Reports whether the calling thread's copies hold their initial values.
 */
int
tls_needed_check(
	void)
{
	unsigned i;

	/* The initialized variable. */
	if (tls_needed_data != 0x0102030405060708LL)
		return 1;

	/* The relocated pointer. */
	if (tls_needed_pointer != &tls_needed_target)
		return 2;

	/* The zero-filled block. */
	for (i = 0; i < sizeof(tls_needed_zero); i++) {
		if (tls_needed_zero[i] != 0)
			return 3;
	}

	/* The block's alignment. */
	if ((opaque_address(tls_needed_zero) & 63UL) != 0)
		return 4;

	/* Succeeded: every value is the initial one. */
	return 0;
}

/*
 * Stores a value in the calling thread's copy.
 */
void
tls_needed_set(
	long long value)
{
	tls_needed_data = value;
	tls_needed_zero[sizeof(tls_needed_zero) - 1U] = 1;
}

/*
 * Reports the calling thread's copy.
 */
long long
tls_needed_get(
	void)
{
	/* Reports the stored value. */
	return tls_needed_data;
}

/*
 * Reports an address the compiler cannot reason about, so that a check of
 * a variable's alignment is made at run time rather than folded away from
 * the alignment the declaration promises.
 */
static unsigned long
opaque_address(
	const void *pointer)
{
	unsigned long address;

	address = (unsigned long)pointer;
	__asm__ volatile("" : "+r"(address));

	/* Reports the address as it is. */
	return address;
}
