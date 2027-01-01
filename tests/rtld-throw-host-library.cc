/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The C++ libraries of tests/rtld-throw-host-test.sh, one by each macro:
 *
 *   THROW_SOURCE	libu.so, whose function throws and has no handler
 *   THROW_THROUGH	libt.so, which catches what libu.so throws, so that the
 *			unwinder looks for the tables of both
 *   THROW_RELOADED	libv.so, which throws and catches by itself, also from
 *			its constructor and its destructor
 */

/* The exception. */
struct throw_error {
	int value;
};

extern "C" {
void throw_count_thrown(void);
void throw_count_caught(void);
void throw_value(int value);
int throw_through(int value);
int throw_within(int value);
}

#if defined(THROW_SOURCE) || defined(THROW_RELOADED)
/* Throws the value. */
__attribute__((noinline)) void
throw_value(
	int value)
{
	throw_error error;

	error.value = value;
	throw_count_thrown();
	throw error;
}
#endif

#if defined(THROW_THROUGH)
/* Catches what the other library throws; -1 when nothing came. */
int
throw_through(
	int value)
{
	int got;

	got = -1;
	try {
		throw_value(value);
	} catch (const throw_error &error) {
		got = error.value;
		throw_count_caught();
	}

	/* The value that came with the exception. */
	return got;
}
#endif

#if defined(THROW_RELOADED)
/* Throws and catches in this library; -1 when nothing came. */
int
throw_within(
	int value)
{
	int got;

	got = -1;
	try {
		throw_value(value);
	} catch (const throw_error &error) {
		got = error.value;
		throw_count_caught();
	}

	/* The value that came with the exception. */
	return got;
}

/* Throws while the library is being opened. */
__attribute__((constructor)) static void
throw_opening()
{
	(void)throw_within(1);
}

/* Throws while it is being closed, and is still mapped. */
__attribute__((destructor)) static void
throw_closing()
{
	(void)throw_within(2);
}
#endif
