/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the static TLS area of an executable: the executable's own
 * thread-local variables, which the linker reaches at fixed offsets from
 * the thread pointer whatever model the compiler chose, in the first
 * thread, in new threads, in a signal handler and in a forked child.
 *
 * Built dynamic (the default), it also checks a library loaded at
 * startup (tls-needed.c: its variables through its own descriptors and
 * one through the executable's initial-exec access), a library opened
 * with dlopen() (tls-dl.c: dynamic blocks, in threads that existed before
 * the dlopen() and after it, and after a dlclose() and a second dlopen())
 * and a C++ thread_local object with a vtable (tls-cxx.cc).  Built with
 * -DTLS_VARIANT_STATIC, it is linked statically and checks only its own
 * variables.
 *
 * Last line: "RESULT PASS" or "RESULT FAIL", and the exit status.
 */

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* The directory the libraries are installed in. */
#if !defined(TLS_DIR)
#define TLS_DIR	"/root/tls"
#endif

/* The value every thread's tls_data starts with. */
#define TLS_DATA_INITIAL	0x1122334455667788LL

/* A 32-byte aligned initialized variable, like Chromium's segment. */
static __thread long long tls_data __attribute__((aligned(32))) = TLS_DATA_INITIAL;

/* A zero-filled block aligned beyond .tdata. */
static __thread unsigned char tls_zero[64] __attribute__((aligned(64)));

/* A pointer in .tdata, which relocation fills in before any thread copies it. */
static int tls_target = 5;
static __thread int *tls_pointer = &tls_target;

/* What the signal handler found: 1 for right values, -1 for wrong ones. */
static volatile sig_atomic_t signal_result;

#if !defined(TLS_VARIANT_STATIC)
/* The library loaded at startup. */
extern __thread int tls_needed_exported;
int tls_needed_check(void);
void tls_needed_set(long long value);
long long tls_needed_get(void);
int tls_cxx_check(void);

/* The library opened with dlopen() and its accessors, while it is open. */
static void *dl_handle;
static int (*dl_check)(void);
static void (*dl_set)(long long);
static long long (*dl_get)(void);

/* The thread that waits for the dlopen() before reading the library. */
static pthread_mutex_t dl_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t dl_opened = PTHREAD_COND_INITIALIZER;
static int dl_ready;
#endif

static unsigned long opaque_address(const void *pointer);
static int check_own(const char *who, int changed);
static void change_own(void);
static void on_signal(int number);
static int check_signal(const char *who);
static void *thread_main(void *argument);
static int check_fork(void);
static int check_control_block(void);
#if !defined(TLS_VARIANT_STATIC)
static int check_needed(const char *who, int changed);
static int open_dl(void);
static int check_dl(const char *who);
static void *early_thread_main(void *argument);
#endif

/*
 * Runs every check in the first thread and in other threads.
 */
int
main(
	void)
{
	pthread_t thread;
	void *thread_result;
	int bad;
	unsigned long thread_pointer;
#if !defined(TLS_VARIANT_STATIC)
	pthread_t early;
	void *early_result;
#endif

	setvbuf(stdout, NULL, _IONBF, 0);
	bad = 0;

	/* Shows where the area is, for a reader of a failure. */
#if defined(__aarch64__) || defined(__riscv)
	thread_pointer = (unsigned long)__builtin_thread_pointer();
#else
	thread_pointer = 0;
#endif
	printf("main: tp=%#lx &tls_data=tp%+ld &tls_zero=tp%+ld\n", thread_pointer,
	       (long)((unsigned long)&tls_data - thread_pointer),
	       (long)((unsigned long)tls_zero - thread_pointer));

	/* The first thread's own variables, then those of the library at startup. */
	bad |= check_own("main", 0);
#if !defined(TLS_VARIANT_STATIC)
	bad |= check_needed("main", 0);
	if (tls_cxx_check() != 0) {
		printf("main: FAIL C++ thread_local\n");
		bad = 1;
	}

	/* A thread that exists before the dlopen() and reads the library after it. */
	if (pthread_create(&early, NULL, early_thread_main, NULL) != 0) {
		printf("FAIL pthread_create early\n");
		return 1;
	}
#endif
	bad |= check_signal("main");
	change_own();

	/* A new thread starts from the initial values, not the first thread's. */
	if (pthread_create(&thread, NULL, thread_main, NULL) != 0) {
		printf("FAIL pthread_create\n");
		return 1;
	}
	pthread_join(thread, &thread_result);
	bad |= (int)(intptr_t)thread_result;

	/* The first thread kept its own values. */
	bad |= check_own("main after thread", 1);

#if !defined(TLS_VARIANT_STATIC)
	/* The library opened later, in this thread and in the early one. */
	bad |= open_dl();
	pthread_mutex_lock(&dl_lock);
	dl_ready = 1;
	pthread_cond_broadcast(&dl_opened);
	pthread_mutex_unlock(&dl_lock);
	pthread_join(early, &early_result);
	bad |= (int)(intptr_t)early_result;

	/* A thread made after the dlopen(). */
	if (pthread_create(&thread, NULL, thread_main, NULL) != 0) {
		printf("FAIL pthread_create after dlopen\n");
		return 1;
	}
	pthread_join(thread, &thread_result);
	bad |= (int)(intptr_t)thread_result;

	/* Closed and opened again, the library starts from its initial values. */
	if (dlclose(dl_handle) != 0) {
		printf("main: FAIL dlclose\n");
		bad = 1;
	}
	bad |= open_dl();
#endif

	/* A forked child has the parent's current values. */
	bad |= check_fork();

	/* The control block survives writes to every variable. */
	bad |= check_control_block();

	printf("%s\n", bad ? "RESULT FAIL" : "RESULT PASS");
	return bad;
}

/*
 * Reports 0 when the calling thread's own variables hold their initial
 * values, or those change_own() stores when changed is set.
 */
static int
check_own(
	const char *who,
	int changed)
{
	long long expected_data;
	unsigned char expected_zero;
	unsigned i;
	int bad;

	bad = 0;
	expected_data = TLS_DATA_INITIAL;
	expected_zero = 0;
	if (changed) {
		expected_data = TLS_DATA_INITIAL + 1;
		expected_zero = 0x5a;
	}

	/* The initialized variable and its alignment. */
	if (tls_data != expected_data) {
		printf("%s: FAIL tls_data=%#llx\n", who, (unsigned long long)tls_data);
		bad = 1;
	}
	if ((opaque_address(&tls_data) & 31U) != 0) {
		printf("%s: FAIL tls_data misaligned at %p\n", who, (void *)&tls_data);
		bad = 1;
	}

	/* The zero-filled block and its alignment. */
	if ((opaque_address(tls_zero) & 63U) != 0) {
		printf("%s: FAIL tls_zero misaligned at %p\n", who, (void *)tls_zero);
		bad = 1;
	}
	for (i = 0; i < sizeof(tls_zero); i++) {
		if (tls_zero[i] != expected_zero) {
			printf("%s: FAIL tls_zero[%u]=%#x\n", who, i, tls_zero[i]);
			bad = 1;
			break;
		}
	}

	/* The relocated pointer. */
	if (tls_pointer != &tls_target) {
		printf("%s: FAIL tls_pointer=%p\n", who, (void *)tls_pointer);
		bad = 1;
	}

	/* Reports what was wrong. */
	return bad;
}

/* Changes the calling thread's own variables. */
static void
change_own(
	void)
{
	tls_data = TLS_DATA_INITIAL + 1;
	memset(tls_zero, 0x5a, sizeof(tls_zero));
}

/* Checks the variables from a signal handler on the thread it interrupts. */
static void
on_signal(
	int number)
{
	(void)number;
	signal_result = check_own("signal", 0) == 0 ? 1 : -1;
}

/* Reports 0 when a signal handler sees the interrupted thread's values. */
static int
check_signal(
	const char *who)
{
	struct sigaction action;

	memset(&action, 0, sizeof(action));
	action.sa_handler = on_signal;
	sigemptyset(&action.sa_mask);
	if (sigaction(SIGUSR1, &action, NULL) != 0) {
		printf("%s: FAIL sigaction\n", who);
		return 1;
	}

	/* Interrupts this thread and waits for the handler's answer. */
	signal_result = 0;
	pthread_kill(pthread_self(), SIGUSR1);
	if (signal_result != 1) {
		printf("%s: FAIL signal handler result %d\n", who, (int)signal_result);
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/* A thread: checks the initial values, its signal handler and the libraries. */
static void *
thread_main(
	void *argument)
{
	int bad;

	(void)argument;
	bad = check_own("thread", 0);
	bad |= check_signal("thread");
	change_own();
	bad |= check_own("thread changed", 1);
#if !defined(TLS_VARIANT_STATIC)
	bad |= check_needed("thread", 0);
	if (tls_cxx_check() != 0) {
		printf("thread: FAIL C++ thread_local\n");
		bad = 1;
	}
	if (dl_handle != NULL)
		bad |= check_dl("thread after dlopen");
#endif

	/* Reports what was wrong. */
	return (void *)(intptr_t)bad;
}

/* Reports 0 when a forked child sees the parent's current values. */
static int
check_fork(
	void)
{
	pid_t child;
	int status;

	child = fork();
	if (child < 0) {
		printf("FAIL fork\n");
		return 1;
	}

	/* The child checks the values the first thread changed, then its own thread. */
	if (child == 0) {
		status = check_own("child", 1);
		if (pthread_self() == (pthread_t)0)
			status = 1;
		_exit(status);
	}

	/* The parent waits for the child's answer. */
	if (waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		printf("FAIL fork child status %#x\n", status);
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reports 0 when the thread's control block still answers after every
 * variable of the area was written: pthread_self(), errno and dlerror()
 * all live in or through it.
 */
static int
check_control_block(
	void)
{
	pthread_t self;
	int bad;

	bad = 0;
	self = pthread_self();
	memset(tls_zero, 0xa5, sizeof(tls_zero));
	tls_data = -1;
#if !defined(TLS_VARIANT_STATIC)
	tls_needed_set(-1);
	tls_needed_exported = -1;
#endif
	if (pthread_self() != self) {
		printf("FAIL pthread_self changed\n");
		bad = 1;
	}

	/* errno is the C library's own thread-local variable. */
	errno = 33;
	if (errno != 33) {
		printf("FAIL errno\n");
		bad = 1;
	}

#if !defined(TLS_VARIANT_STATIC)
	/* dlerror() keeps its message in the control block. */
	if (dlopen("/nonexistent/tls-variant.so", RTLD_NOW) != NULL || dlerror() == NULL) {
		printf("FAIL dlerror\n");
		bad = 1;
	}
#endif

	/* Reports what was wrong. */
	return bad;
}

#if !defined(TLS_VARIANT_STATIC)
/* Reports 0 when the library loaded at startup gives the expected values. */
static int
check_needed(
	const char *who,
	int changed)
{
	int code;

	(void)changed;
	code = tls_needed_check();
	if (code != 0) {
		printf("%s: FAIL needed library check %d\n", who, code);
		return 1;
	}
	if (tls_needed_exported != 0x5a5a1234) {
		printf("%s: FAIL tls_needed_exported=%#x\n", who, tls_needed_exported);
		return 1;
	}

	/* This thread's copies are its own. */
	tls_needed_set(0x1234);
	tls_needed_exported = 7;
	if (tls_needed_get() != 0x1234 || tls_needed_exported != 7) {
		printf("%s: FAIL needed library store\n", who);
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/* Opens the library and checks it in the first thread. */
static int
open_dl(
	void)
{
	dl_handle = dlopen(TLS_DIR "/libtls-dl.so", RTLD_NOW);
	if (dl_handle == NULL) {
		printf("main: FAIL dlopen %s\n", dlerror());
		return 1;
	}
	dl_check = (int (*)(void))dlsym(dl_handle, "tls_dl_check");
	dl_set = (void (*)(long long))dlsym(dl_handle, "tls_dl_set");
	dl_get = (long long (*)(void))dlsym(dl_handle, "tls_dl_get");
	if (dl_check == NULL || dl_set == NULL || dl_get == NULL) {
		printf("main: FAIL dlsym\n");
		return 1;
	}

	/* Reports what the first thread sees. */
	return check_dl("main dlopen");
}

/* Reports 0 when the opened library gives the calling thread its own values. */
static int
check_dl(
	const char *who)
{
	int code;

	code = dl_check();
	if (code != 0) {
		printf("%s: FAIL dlopen library check %d\n", who, code);
		return 1;
	}
	dl_set(0x4242);
	if (dl_get() != 0x4242) {
		printf("%s: FAIL dlopen library store\n", who);
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/* A thread that exists before the dlopen() and reads the library after it. */
static void *
early_thread_main(
	void *argument)
{
	int bad;

	(void)argument;
	bad = check_own("early", 0);
	pthread_mutex_lock(&dl_lock);
	while (!dl_ready)
		pthread_cond_wait(&dl_opened, &dl_lock);
	pthread_mutex_unlock(&dl_lock);
	if (dl_handle == NULL)
		return (void *)1;
	bad |= check_dl("early after dlopen");

	/* Reports what was wrong. */
	return (void *)(intptr_t)bad;
}
#endif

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
