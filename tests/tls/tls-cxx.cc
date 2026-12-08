/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A C++ thread_local object with a virtual function, constant-initialized,
 * so that its vtable pointer sits in .tdata and a relative relocation
 * fills it in: the shape of the object whose zero vtable pointer made the
 * first Chromium thread fault on a thread pointer without the static area.
 */

/* An object whose value a virtual function reports. */
struct tls_cxx_counter {
	constexpr tls_cxx_counter() : value(7) {}
	virtual int get() const { return value; }
	int value;
};

/* The derived object, whose function doubles the value. */
struct tls_cxx_twice : tls_cxx_counter {
	constexpr tls_cxx_twice() {}
	int get() const override { return value * 2; }
};

/*
 * Reports the calling thread's object through a function the compiler
 * cannot see through, so that the call stays virtual.
 */
__attribute__((noinline)) static tls_cxx_counter &
tls_cxx_object()
{
	static thread_local tls_cxx_twice object;

	/* Reports the thread's own object. */
	return object;
}

/*
 * Reports 0 when the calling thread's object answers through its vtable.
 */
extern "C" int
tls_cxx_check(void)
{
	tls_cxx_counter *counter;
	int value;

	/* The object, then its virtual function. */
	counter = &tls_cxx_object();
	value = counter->get();
	if (value != 14)
		return 1;

	/* Changes this thread's copy only. */
	counter->value++;

	/* Succeeded. */
	return 0;
}
