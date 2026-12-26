/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * XSI 48-bit linear congruential random number family.
 */

#include <stdint.h>
#include <stdlib.h>

#define MASK48 0xffffffffffffULL

static unsigned short global_state[3] = { 0x330e, 0xabcd, 0x1234 };
static unsigned short saved_state[3];
static uint64_t multiplier = 0x5deece66dULL;
static unsigned short addend = 0x000b;
static volatile unsigned global_lock;

static void
lock_state(void)
{
	while (__atomic_exchange_n(&global_lock, 1U, __ATOMIC_ACQUIRE) != 0)
		;
}

static void
unlock_state(void)
{
	__atomic_store_n(&global_lock, 0U, __ATOMIC_RELEASE);
}

static uint64_t
unpack(const unsigned short state[3])
{
	return (uint64_t)state[0] | ((uint64_t)state[1] << 16) |
	    ((uint64_t)state[2] << 32);
}

static void
pack(unsigned short state[3], uint64_t value)
{
	state[0] = (unsigned short)value;
	state[1] = (unsigned short)(value >> 16);
	state[2] = (unsigned short)(value >> 32);
}

/*
 * Advances a state by one step of the congruential generator with the
 * multiplier and addend the caller gives.  Touches no shared variable.
 */
static uint64_t
step(
	unsigned short state[3],
	uint64_t factor,
	unsigned short increment)
{
	uint64_t value = (unpack(state) * factor + increment) & MASK48;
	pack(state, value);
	return value;
}

/*
 * Copies the multiplier and the addend of the generator under the lock, so
 * that a step on the caller's own state is not torn by a concurrent
 * srand48, seed48 or lcong48.
 */
static void
parameters_copy(
	uint64_t *factor,
	unsigned short *increment)
{
	lock_state();
	*factor = multiplier;
	*increment = addend;
	unlock_state();
}

double
erand48(unsigned short state[3])
{
	uint64_t factor;
	unsigned short increment;

	parameters_copy(&factor, &increment);
	return (double)step(state, factor, increment) / 281474976710656.0;
}

long
nrand48(unsigned short state[3])
{
	uint64_t factor;
	unsigned short increment;

	parameters_copy(&factor, &increment);
	return (long)(step(state, factor, increment) >> 17);
}

long
jrand48(unsigned short state[3])
{
	uint64_t factor;
	unsigned short increment;

	parameters_copy(&factor, &increment);
	return (long)(int32_t)(step(state, factor, increment) >> 16);
}

double
drand48(void)
{
	double result;
	lock_state();
	result = (double)step(global_state, multiplier, addend) /
	    281474976710656.0;
	unlock_state();
	return result;
}

long
lrand48(void)
{
	long result;
	lock_state();
	result = (long)(step(global_state, multiplier, addend) >> 17);
	unlock_state();
	return result;
}

long
mrand48(void)
{
	long result;
	lock_state();
	result = (long)(int32_t)(step(global_state, multiplier, addend) >> 16);
	unlock_state();
	return result;
}

void
srand48(long seed)
{
	lock_state();
	global_state[0] = 0x330e;
	global_state[1] = (unsigned short)seed;
	global_state[2] = (unsigned short)((unsigned long)seed >> 16);
	multiplier = 0x5deece66dULL;
	addend = 0x000b;
	unlock_state();
}

unsigned short *
seed48(unsigned short seed[3])
{
	lock_state();
	saved_state[0] = global_state[0];
	saved_state[1] = global_state[1];
	saved_state[2] = global_state[2];
	global_state[0] = seed[0];
	global_state[1] = seed[1];
	global_state[2] = seed[2];
	multiplier = 0x5deece66dULL;
	addend = 0x000b;
	unlock_state();
	return saved_state;
}

void
lcong48(unsigned short parameters[7])
{
	lock_state();
	global_state[0] = parameters[0];
	global_state[1] = parameters[1];
	global_state[2] = parameters[2];
	multiplier = unpack(parameters + 3);
	addend = parameters[6];
	unlock_state();
}

void __random48_fork_lock(void);
void __random48_fork_unlock(void);

/*
 * Acquires the 48-bit random state spin lock before fork().
 */
void
__random48_fork_lock(
	void)
{
	/* Holds global_lock across fork() so the child sees consistent parameters. */
	lock_state();
}

/*
 * Releases the 48-bit random state spin lock after fork().
 */
void
__random48_fork_unlock(
	void)
{
	/* Gives global_lock back in both parent and child. */
	unlock_state();
}
