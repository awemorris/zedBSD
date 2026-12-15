/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the x86_64 early console's output ownership (BUG-887).
 *
 * It links the real src/hal/x86_64/bsp-pcat/cons.c, built with
 * -DKERN_CONSOLE_OUTPUT_TEST, and drives it from two threads that stand for
 * two CPUs (pcat_console_output_test_set_cpu).  One case per process:
 *
 *   pcat-cons-ownership-host-test T1 .. T5
 *
 * tests/pcat-cons-ownership-host-test.sh builds it, runs every case in a
 * process of its own under timeout, and runs the static checks of the call
 * sites.  The cases:
 *
 *   T1  a CPU that holds the console abandons it and stops; another CPU gets
 *       the console at once (no fatal mark needed)
 *   T2  a CPU holds the console and keeps running, never releasing; with the
 *       fatal mark set another CPU gets through after the bound, gets an
 *       unowned token, a nested begin does not wait again (the clock is not
 *       read), every end is harmless, and the state is the owner's until it
 *       releases, then 0
 *   T3  without the fatal mark another CPU waits until the owner releases
 *       and then owns the console (output stays serialized)
 *   T4  an abandon by a CPU that does not hold the console changes nothing
 *   T5  recursion on one CPU is as before; abandon clears every level
 *
 * The functions the fix adds are weak references, so the same test source
 * builds against a cons.c without them (the unfixed one): T1 and T2 then
 * report FAIL because the second CPU never gets the console.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

uint64_t pcat_cons_output_begin(void);
void pcat_cons_output_end(uint64_t);
void pcat_console_output_test_set_cpu(uint32_t);

/* Added by the fix; absent in the unfixed cons.c. */
extern void pcat_cons_output_abandon(void) __attribute__((weak));
extern void pcat_cons_output_fatal(void) __attribute__((weak));
extern void pcat_console_output_test_clock(uint64_t, uint64_t) __attribute__((weak));
extern uint32_t pcat_console_output_test_clock_reads(void) __attribute__((weak));
extern uint64_t pcat_console_output_test_raw_state(uint32_t *, uint32_t *) __attribute__((weak));

/* Stubs for what cons.c calls outside itself. */
const unsigned char drv_pcat_vgafont16[256 * 16];
void asm_outb(unsigned p, unsigned v) { (void)p; (void)v; }
void drv_pcat_splash_step(void) {}
void drv_pcat_splash_start(void) {}
void *kernel_putc;
const void *bsp_boot_framebuffer(void) { return 0; }
void *hal_get_arch_handoff(void) { return 0; }
void hal_irq_mask(unsigned i) { (void)i; }
void hal_atomic_relax(void) { __builtin_ia32_pause(); }

#define WAIT_TSC	(1ULL << 32)
#define TOKEN_UNOWNED	2U

static volatile int b_owns;
static volatile int b_go;
static volatile int b_released;
static volatile int a_done;
static volatile int a_unowned;
static volatile int a_after_release;
static int failures;

#define CHECK(cond, ...) \
	do { \
		if (!(cond)) { \
			printf("FAIL %s: ", name); \
			printf(__VA_ARGS__); \
			printf("\n"); \
			failures++; \
		} \
	} while (0)

static uint64_t
raw_state(uint32_t *fatal, uint32_t *lockless)
{
	if (fatal != NULL)
		*fatal = 0;
	if (lockless != NULL)
		*lockless = 0;
	if (pcat_console_output_test_raw_state == NULL)
		return ~0ULL;
	return pcat_console_output_test_raw_state(fatal, lockless);
}

static uint32_t
clock_reads(void)
{
	if (pcat_console_output_test_clock_reads == NULL)
		return 0;
	return pcat_console_output_test_clock_reads();
}

static void
set_clock(uint64_t start, uint64_t step)
{
	if (pcat_console_output_test_clock != NULL)
		pcat_console_output_test_clock(start, step);
}

static void
abandon(void)
{
	if (pcat_cons_output_abandon != NULL)
		pcat_cons_output_abandon();
}

static void
mark_fatal(void)
{
	if (pcat_cons_output_fatal != NULL)
		pcat_cons_output_fatal();
}

/* Waits up to ms milliseconds for *flag; reports whether it became set. */
static int
wait_flag(volatile int *flag, int ms)
{
	int i;

	for (i = 0; i < ms && !*flag; i++)
		usleep(1000);
	return *flag != 0;
}

static unsigned mode;

/* The owning CPU of every case. */
static void *
cpu_b(void *arg)
{
	uint64_t t;
	uint64_t n;

	(void)arg;
	pcat_console_output_test_set_cpu(1);
	t = pcat_cons_output_begin();
	n = pcat_cons_output_begin();	/* depth 2: inside hal_printf inside hal_fatal */
	b_owns = 1;
	if (mode == 1) {
		/* hal_cpu_park: gives up the console and stops. */
		abandon();
		for (;;)
			pause();
	}
	if (mode == 2 || mode == 3 || mode == 4) {
		/* Keeps the console until told, then releases it. */
		while (!b_go)
			usleep(1000);
		b_released = 1;
		pcat_cons_output_end(n);
		pcat_cons_output_end(t);
		for (;;)
			pause();
	}
	return NULL;
}

/* The other CPU: asks for the console the way hal_fatal does. */
static void *
cpu_a(void *arg)
{
	uint64_t t;
	uint64_t n;

	(void)arg;
	pcat_console_output_test_set_cpu(0);
	t = pcat_cons_output_begin();
	a_unowned = (t & TOKEN_UNOWNED) != 0;
	a_after_release = b_released;
	n = pcat_cons_output_begin();	/* hal_printf inside the report */
	pcat_cons_output_end(n);
	pcat_cons_output_end(t);
	a_done = 1;
	return NULL;
}

static pthread_t thread_a;
static pthread_t thread_b;

static void
start_b(unsigned m)
{
	mode = m;
	pthread_create(&thread_b, NULL, cpu_b, NULL);
	if (!wait_flag(&b_owns, 3000)) {
		printf("FAIL: B never took the console\n");
		exit(1);
	}
}

static void
start_a(void)
{
	pthread_create(&thread_a, NULL, cpu_a, NULL);
}

static void
t1(const char *name)
{
	uint32_t f;
	uint32_t l;
	uint64_t s;

	/* B owns at depth 2, abandons and stops; A asks without any fatal mark. */
	start_b(1);
	start_a();
	CHECK(wait_flag(&a_done, 3000), "A did not get the console after B abandoned it (hang)");
	if (a_done) {
		s = raw_state(&f, &l);
		CHECK(!a_unowned, "A got an unowned token without any wait");
		CHECK(s == 0 || s == ~0ULL, "state %llx after A ended", (unsigned long long)s);
		CHECK(f == 0 && l == 0, "marks set (fatal=%u lockless=%u) though no fatal report ran", f, l);
	}
}

static void
t2(const char *name)
{
	uint32_t f;
	uint32_t l;
	uint32_t reads;
	uint64_t s;
	uint64_t t;
	uint64_t n;

	/* B owns at depth 2 and keeps running; A is a fatal report. */
	set_clock(0, WAIT_TSC / 4);
	start_b(2);
	mark_fatal();
	start_a();
	CHECK(wait_flag(&a_done, 3000), "A did not get through the bounded wait (hang)");
	if (!a_done)
		return;
	CHECK(a_unowned, "A's token was not unowned");
	reads = clock_reads();
	CHECK(reads >= 2, "the bound was not measured by the clock (%u reads)", reads);
	s = raw_state(&f, &l);
	CHECK(f == 1 && l == 1, "fatal=%u lockless=%u, expected both set", f, l);
	CHECK(s == ((1ULL << 32) | 2U) || s == ~0ULL,
	    "ownership was taken or changed (state %llx)", (unsigned long long)s);

	/* An output after the bound ran out does not wait or read the clock again. */
	pcat_console_output_test_set_cpu(0);
	t = pcat_cons_output_begin();
	n = pcat_cons_output_begin();
	CHECK((t & TOKEN_UNOWNED) != 0 && (n & TOKEN_UNOWNED) != 0, "later begin owned");
	CHECK(clock_reads() == reads, "a later begin read the clock (%u -> %u)", reads, clock_reads());
	pcat_cons_output_end(n);
	pcat_cons_output_end(t);
	s = raw_state(NULL, NULL);
	CHECK(s == ((1ULL << 32) | 2U) || s == ~0ULL,
	    "state changed by an unowned end (%llx)", (unsigned long long)s);

	/* The owner releases after all: no trap, state 0, marks stay. */
	b_go = 1;
	usleep(100000);
	s = raw_state(&f, &l);
	CHECK(b_released, "B did not release");
	CHECK(s == 0 || s == ~0ULL, "state %llx after the owner released", (unsigned long long)s);
	CHECK(f == 1 && l == 1, "marks were cleared");

	/* A free console is owned again, not skipped. */
	t = pcat_cons_output_begin();
	CHECK((t & TOKEN_UNOWNED) == 0, "a free console gave an unowned token");
	pcat_cons_output_end(t);
	s = raw_state(NULL, NULL);
	CHECK(s == 0 || s == ~0ULL, "state %llx at the end", (unsigned long long)s);
}

static void
t3(const char *name)
{
	/* A would end at once if the wait were bounded; the clock says it is long over. */
	set_clock(0, WAIT_TSC);
	start_b(3);
	start_a();
	usleep(300000);
	CHECK(!a_done, "A went on while B owned the console and no fatal report ran");
	CHECK(clock_reads() == 0, "the wait read the clock without a fatal mark (%u)", clock_reads());
	b_go = 1;
	CHECK(wait_flag(&a_done, 3000), "A did not get the console after B released it");
	CHECK(a_after_release, "A got the console before B released it");
	CHECK(!a_unowned, "A's token was unowned");
	CHECK(raw_state(NULL, NULL) == 0 || raw_state(NULL, NULL) == ~0ULL, "state not 0 at the end");
}

static void
t4(const char *name)
{
	uint64_t t;
	uint64_t before;
	uint64_t after;

	/* B owns; A's abandon changes nothing and B's end still works. */
	start_b(4);
	pcat_console_output_test_set_cpu(0);
	before = raw_state(NULL, NULL);
	abandon();
	after = raw_state(NULL, NULL);
	CHECK(before == after, "a CPU that does not own abandoned (%llx -> %llx)",
	    (unsigned long long)before, (unsigned long long)after);
	CHECK(before == ((1ULL << 32) | 2U) || before == ~0ULL, "state %llx, expected B at depth 2",
	    (unsigned long long)before);
	b_go = 1;
	usleep(100000);
	after = raw_state(NULL, NULL);
	CHECK(after == 0 || after == ~0ULL, "state %llx after B ended", (unsigned long long)after);

	/* Nobody owns: abandon is a no-op too. */
	abandon();
	after = raw_state(NULL, NULL);
	CHECK(after == 0 || after == ~0ULL, "abandon of a free console left %llx", (unsigned long long)after);
	t = pcat_cons_output_begin();
	pcat_cons_output_end(t);
}

static void
t5(const char *name)
{
	uint64_t t1v;
	uint64_t t2v;
	uint64_t t3v;
	uint64_t s;

	pcat_console_output_test_set_cpu(0);
	set_clock(0, WAIT_TSC);
	mark_fatal();
	t1v = pcat_cons_output_begin();
	t2v = pcat_cons_output_begin();
	t3v = pcat_cons_output_begin();
	s = raw_state(NULL, NULL);
	CHECK(s == 3U || s == ~0ULL, "depth after three begins: %llx", (unsigned long long)s);
	CHECK(((t1v | t2v | t3v) & TOKEN_UNOWNED) == 0, "an own recursion gave an unowned token");
	CHECK(clock_reads() == 0, "an own recursion read the clock");
	pcat_cons_output_end(t3v);
	s = raw_state(NULL, NULL);
	CHECK(s == 2U || s == ~0ULL, "depth after one end: %llx", (unsigned long long)s);
	pcat_cons_output_end(t2v);
	pcat_cons_output_end(t1v);
	s = raw_state(NULL, NULL);
	CHECK(s == 0 || s == ~0ULL, "state %llx after all ends", (unsigned long long)s);

	/* Abandon clears every level at once. */
	t1v = pcat_cons_output_begin();
	t2v = pcat_cons_output_begin();
	abandon();
	s = raw_state(NULL, NULL);
	CHECK(pcat_cons_output_abandon == NULL || s == 0, "abandon left %llx", (unsigned long long)s);
	(void)t1v;
	(void)t2v;
}

int
main(int argc, char **argv)
{
	const char *name;

	if (argc < 2) {
		printf("usage: %s T1..T5\n", argv[0]);
		return 2;
	}
	name = argv[1];
	if (strcmp(name, "T1") == 0)
		t1(name);
	else if (strcmp(name, "T2") == 0)
		t2(name);
	else if (strcmp(name, "T3") == 0)
		t3(name);
	else if (strcmp(name, "T4") == 0)
		t4(name);
	else if (strcmp(name, "T5") == 0)
		t5(name);
	else {
		printf("unknown case %s\n", name);
		return 2;
	}
	if (failures != 0)
		return 1;
	printf("PASS %s\n", name);
	fflush(stdout);
	_exit(0);
}
