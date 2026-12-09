/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The library tls-variant opens with dlopen(): its thread-local variables
 * stay dynamic, one block per thread allocated at the first access.
 */

/* An initialized variable. */
static __thread long long tls_dl_data = 0x7766554433221100LL;

/*
 * A zero-filled block aligned beyond .tdata, so that a segment placed
 * after other data starts off its own alignment.
 */
static __thread unsigned char tls_dl_zero[48] __attribute__((aligned(32)));

static unsigned long opaque_address(const void *pointer);
int tls_dl_check(void);
void tls_dl_set(long long value);
long long tls_dl_get(void);

/*
 * Reports whether the calling thread's copies hold their initial values.
 */
int
tls_dl_check(
	void)
{
	unsigned i;

	/* The initialized variable. */
	if (tls_dl_data != 0x7766554433221100LL)
		return 1;

	/* The zero-filled block. */
	for (i = 0; i < sizeof(tls_dl_zero); i++) {
		if (tls_dl_zero[i] != 0)
			return 2;
	}

	/* The block's alignment. */
	if ((opaque_address(tls_dl_zero) & 31UL) != 0)
		return 3;

	/* Succeeded: every value is the initial one. */
	return 0;
}

/*
 * Stores a value in the calling thread's copy.
 */
void
tls_dl_set(
	long long value)
{
	tls_dl_data = value;
	tls_dl_zero[0] = 1;
}

/*
 * Reports the calling thread's copy.
 */
long long
tls_dl_get(
	void)
{
	/* Reports the stored value. */
	return tls_dl_data;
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
