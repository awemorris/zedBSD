/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD C library signal support.
 */

#include "syscall.h"
#include "signal-internal.h"
#include "sigval-word.h"
#include <uapi/syscall.h>
#include <errno.h>
#include <signal.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
extern void __signal_restorer(void);

/*
 * The public ucontext_t is the kernel's struct uapi_ucontext with POSIX's
 * member types.  The checks live here and not in <signal.h>, which a C89
 * compiler with -pedantic must still read.
 */
_Static_assert(
	sizeof(ucontext_t) == sizeof(struct uapi_ucontext),
	"ucontext_t must have the size of the kernel context");
#if defined(__LP64__)
_Static_assert(
	offsetof(ucontext_t, uc_link) == offsetof(struct uapi_ucontext, uc_link),
	"ucontext_t uc_link must be where the kernel puts it");
#elif defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
_Static_assert(
	offsetof(ucontext_t, uc_link) == offsetof(struct uapi_ucontext, uc_link) + 4U,
	"ucontext_t uc_link must be where the kernel puts it");
#else
_Static_assert(
	offsetof(ucontext_t, uc_link) == offsetof(struct uapi_ucontext, uc_link),
	"ucontext_t uc_link must be where the kernel puts it");
#endif
_Static_assert(
	offsetof(ucontext_t, uc_sigmask) == offsetof(struct uapi_ucontext, uc_sigmask),
	"ucontext_t uc_sigmask must be where the kernel puts it");
_Static_assert(
	offsetof(ucontext_t, uc_mcontext) == offsetof(struct uapi_ucontext, uc_mcontext),
	"ucontext_t uc_mcontext must be where the kernel puts it");
_Static_assert(
	offsetof(ucontext_t, uc_stack) == offsetof(struct uapi_ucontext, uc_stack),
	"ucontext_t uc_stack must be where the kernel puts it");
_Static_assert(
	offsetof(ucontext_t, uc_reserved) == offsetof(struct uapi_ucontext, uc_reserved),
	"ucontext_t uc_reserved must be where the kernel puts it");
#if !defined(__LP64__)
_Static_assert(
	offsetof(ucontext_t, uc_stack_reserved) + sizeof(int32_t[3]) ==
	offsetof(ucontext_t, uc_reserved),
	"ucontext_t uc_stack padding must reach uc_reserved");
#endif

#define PUBLIC_SIGNAL_MASK (((sigset_t)1ULL << (unsigned)SIGRTMAX) - 1ULL)

struct signal_name {
	int number;
	const char *name;
};

static const struct signal_name signal_names[] = {
    {SIGHUP, "HUP"},	   {SIGINT, "INT"},   {SIGQUIT, "QUIT"},
    {SIGILL, "ILL"},	   {SIGTRAP, "TRAP"}, {SIGABRT, "ABRT"},
    {SIGVTALRM, "VTALRM"}, {SIGFPE, "FPE"},   {SIGKILL, "KILL"},
    {SIGBUS, "BUS"},	   {SIGSEGV, "SEGV"}, {SIGPROF, "PROF"},
    {SIGPIPE, "PIPE"},	   {SIGALRM, "ALRM"}, {SIGTERM, "TERM"},
    {SIGUSR1, "USR1"},	   {SIGUSR2, "USR2"}, {SIGCHLD, "CHLD"},
    {SIGCONT, "CONT"},	   {SIGSTOP, "STOP"}, {SIGTSTP, "TSTP"},
    {SIGTTIN, "TTIN"},	   {SIGTTOU, "TTOU"}, {SIGURG, "URG"},
    {SIGWINCH, "WINCH"},   {SIGIO, "IO"},     {SIGXCPU, "XCPU"},
    {SIGXFSZ, "XFSZ"},
};

/*
 * The signals this process has ever given a handler of its own.  A
 * posix_spawn child, which runs in this process's memory until it
 * execs, puts these back to their default first, so that no handler of
 * the parent runs in it.
 */
sigset_t __libc_caught_signals;

/*
 * Per-signal interrupt bits set by siginterrupt(3) and read by signal(3).
 *
 * Zero-initialized at process start so signal(3) sets SA_RESTART by default.
 * Stored as an array of unsigned int words and accessed with 32-bit atomic
 * operations so concurrent threads and signal handlers cannot corrupt it
 * without locks or libatomic.
 */
unsigned int __libc_signal_interrupt_words[LIBC_SIGNAL_INTERRUPT_WORDS]
	__attribute__((visibility("hidden")));

/* A 32 bit word of the caught set, which is read as a sigset_t elsewhere. */
typedef uint32_t __attribute__((may_alias)) caught_word_t;

static void caught_signal_note(int signo, int caught);
static int public_signal_valid(int signo);
static intptr_t call(uint32_t n, uintptr_t a, uintptr_t b, uintptr_t c);
static int sigset_signo(int signo);
static int decimal_signal(const char *name, int *number);
static int realtime_offset(const char *name, const char *prefix, int *offset);
static const char *signal_description(int number);

/*
 * Sets the action of a signal without noting it in __libc_caught_signals.
 * A posix_spawn child, which runs in its parent's memory, puts the
 * parent's handlers back to their default with this, and must not change
 * what the parent has noted.  Returns 0, or -1 with errno.
 */
int
__libc_sigaction_nocatch(
	int signo,
	const struct sigaction *action,
	struct sigaction *old_action)
{
	struct sigaction copy;
	int valid;
	int status;

	/* Refuses a signal a program may not handle. */
	valid = public_signal_valid(signo);
	if (!valid) {
		errno = EINVAL;
		return -1;
	}

	/*
	 * Hands the kernel a copy with the library's restorer and a public mask.
	 * The kernel reads the handler as the whole 64-bit word it shares with
	 * the pointer; where a pointer is 32 bits it fills only one half of the
	 * word (the upper one on a big-endian processor), so the word is set
	 * from the pointer.
	 */
	if (action != NULL) {
		copy = *action;
		copy.__sa_handler_value = (uint64_t)(uintptr_t)copy.sa_handler;
		copy.sa_mask &= PUBLIC_SIGNAL_MASK;
		copy.__sa_reserved = 0;
		copy.sa_restorer = (uint64_t)(uintptr_t)__signal_restorer;
		action = &copy;
	}

	/* Sets the action; the kernel sets errno on a failure. */
	status = (int)call(KERN_SYS_sigaction,
			   signo,
			   (uintptr_t)action,
			   (uintptr_t)old_action);
	if (status != 0)
		return status;

	/* The previous handler, which the kernel wrote as the whole word, as the pointer. */
	if (old_action != NULL)
		old_action->sa_handler = (void (*)(int))(uintptr_t)old_action->__sa_handler_value;

	/* Succeeded: the action is set. */
	return 0;
}

/*
 * Notes a signal in __libc_caught_signals, or takes it out.  The update
 * is atomic on the 32 bit word that holds the signal's bit: a 32 bit
 * platform has no lock-free 64 bit atomic.  The word is found from the
 * signal's bit and the byte order, so that a reader of the whole
 * sigset_t sees it.
 */
static void
caught_signal_note(
	int signo,
	int caught)
{
	caught_word_t *words;
	unsigned bit;
	unsigned word;
	uint32_t mask;

	/* The word of the bit, and where the byte order puts it. */
	bit = (unsigned)signo - 1U;
	word = bit / 32U;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	word = (unsigned)(sizeof(sigset_t) / sizeof(uint32_t)) - 1U - word;
#endif
	words = (caught_word_t *)(void *)&__libc_caught_signals;
	mask = (uint32_t)1U << (bit % 32U);

	/* Notes the signal, or takes it out. */
	if (caught)
		(void)__atomic_fetch_or(&words[word], mask, __ATOMIC_SEQ_CST);
	else
		(void)__atomic_fetch_and(&words[word], ~mask, __ATOMIC_SEQ_CST);
}

/*
 * Implements the sigaction operation.
 */
int
sigaction(
	int signo,
	const struct sigaction *action,
	struct sigaction *old_action)
{
	void (*handler)(int);
	int status;

	/* The new handler, read before the old action is written over it. */
	handler = SIG_DFL;
	if (action != NULL)
		handler = action->sa_handler;

	/* Sets the action. */
	status = __libc_sigaction_nocatch(signo, action, old_action);
	if (status != 0)
		return status;

	/*
	 * __libc_caught_signals notes a handler of the process's own, which
	 * a posix_spawn child puts back to its default before it execs.  The
	 * default and ignoring are not handlers of the process: a signal
	 * given back to either leaves the set, so that the child does not
	 * undo what the program has set for it (an ignored signal stays so).
	 * The set is changed atomically, a 32 bit word at a time (a 32 bit
	 * platform has no lock-free 64 bit update): threads, and handlers that
	 * run sigaction, change it at the same time.  The kernel's action and
	 * the set are not changed together, so threads that set one signal
	 * at once can leave them differing; that is the program's race.
	 */
	if (action != NULL)
		caught_signal_note(signo,
				   handler != SIG_DFL && handler != SIG_IGN);

	/* Succeeded: the action is set. */
	return 0;
}

/*
 * Makes the whole mask a thread is to have from a program's whole mask:
 * the program's public signals as given, and the library's reserved
 * signals (above SIGRTMAX, such as the SIGEV_THREAD wake) as the thread
 * has them now.
 *
 * A program replaces its mask with one that cannot name the reserved
 * signals (sigprocmask SIG_SETMASK, sigsuspend, ppoll, pselect).  Taking
 * them from the program would unblock the wake in a program thread, which
 * the kernel may then pick for a timer's wake, so that the thread's
 * blocking call returns EINTR (BUG-046).  Returns 0, or -1 with errno.
 */
int
__libc_signal_mask_keep_reserved(
	const sigset_t *set,
	sigset_t *result)
{
	sigset_t current;
	intptr_t status;

	/* Reads the thread's mask as it is now. */
	status = call(KERN_SYS_sigprocmask, SIG_BLOCK, 0, (uintptr_t)&current);
	if (status < 0)
		return -1;

	/* Takes the public signals from the program and the reserved ones from the thread. */
	*result = (*set & PUBLIC_SIGNAL_MASK) | (current & ~PUBLIC_SIGNAL_MASK);

	/* Succeeded: the mask is stored. */
	return 0;
}

/*
 * Implements the sigprocmask operation.
 */
int
sigprocmask(
	int how,
	const sigset_t *set,
	sigset_t *old_set)
{
	sigset_t copy;
	int kept;

	/*
	 * A program changes only the public signals.  A whole new mask keeps
	 * the thread's reserved signals as they are; a block or an unblock
	 * leaves them out.
	 */
	if (set != NULL && how == SIG_SETMASK) {
		kept = __libc_signal_mask_keep_reserved(set, &copy);
		if (kept != 0)
			return -1;
		set = &copy;
	} else if (set != NULL) {
		copy = *set;
		copy &= PUBLIC_SIGNAL_MASK;
		set = &copy;
	}

	/* Handles a failed call operation. */
	if (call(KERN_SYS_sigprocmask, how, (uintptr_t)set,
		 (uintptr_t)old_set) < 0)

		/* Reports operation failure. */
		return -1;

	/* Handles the old set availability. */
	if (old_set != NULL)
		*old_set &= PUBLIC_SIGNAL_MASK;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the sigpending operation.
 */
int
sigpending(
	sigset_t *set)
{
	int result;

	result = (int)call(KERN_SYS_sigpending, (uintptr_t)set, 0, 0);

	/* Handles the set availability. */
	if (result == 0 && set != NULL)
		*set &= PUBLIC_SIGNAL_MASK;
	/* Returns the computed result. */
	return result;
}

/*
 * Implements the sigsuspend operation.
 */
int
sigsuspend(
	const sigset_t *set)
{
	sigset_t copy;
	int status;
	int kept;

	/* The mask to wait with keeps the thread's reserved signals. */
	if (set != NULL) {
		kept = __libc_signal_mask_keep_reserved(set, &copy);
		if (kept != 0)
			return -1;
		set = &copy;
	}

	/* Waits for a signal with the mask; the kernel reports EINTR. */
	status = (int)call(KERN_SYS_sigsuspend, (uintptr_t)set, 0, 0);

	/* Reports what the wait ended with (-1 and EINTR after a signal). */
	return status;
}

/*
 * Implements the kill operation.
 */
int
kill(
	pid_t pid,
	int signo)
{
	int function_result;

	/* Handles the signo condition. */
	if (signo < 0 || signo > SIGRTMAX) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_kill, pid, signo, 0);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Installs a signal handler with BSD semantics.
 *
 * Sets SA_RESTART unless siginterrupt(3) has marked the signal as
 * interrupting, leaves sa_mask empty, and returns the previous handler
 * or SIG_ERR on failure.
 */
sighandler_t
signal(
	int s,
	sighandler_t h)
{
	struct sigaction action;
	struct sigaction old_action;
	unsigned int word_value;
	unsigned int bit_mask;
	size_t bit_index;
	size_t word_index;
	int valid;
	int status;

	/* Prepares the new action with an empty mask and BSD restart semantics. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = h;
	(void)sigemptyset(&action.sa_mask);
	action.sa_flags = SA_RESTART;

	/* Omits SA_RESTART when siginterrupt(3) marked this signal interrupting. */
	valid = public_signal_valid(s);
	if (valid) {
		bit_index = (size_t)(s - 1);
		word_index = bit_index / LIBC_SIGNAL_INTERRUPT_BITS;
		bit_mask = 1U << (bit_index % LIBC_SIGNAL_INTERRUPT_BITS);
		word_value = __atomic_load_n(
			&__libc_signal_interrupt_words[word_index],
			__ATOMIC_SEQ_CST);
		if ((word_value & bit_mask) != 0U)
			action.sa_flags = 0;
	}

	/* Installs the action through sigaction, which validates s and sets errno. */
	status = sigaction(s, &action, &old_action);
	if (status != 0)
		return SIG_ERR;

	/* Succeeded: returns the previous disposition. */
	return old_action.sa_handler;
}

/*
 * Implements the sigemptyset operation.
 */
int
sigemptyset(
	sigset_t *set)
{
	/* Handles the set availability. */
	if (set == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	*set = 0;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the sigfillset operation.
 */
int
sigfillset(
	sigset_t *set)
{
	/* Handles the set availability. */
	if (set == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	*set = PUBLIC_SIGNAL_MASK;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the sigaddset operation.
 */
int
sigaddset(
	sigset_t *set,
	int signo)
{
	/* Handles a failed sigset signo operation. */
	if (set == NULL || !sigset_signo(signo)) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	*set |= (sigset_t)1ULL << ((unsigned)signo - 1U);
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the sigdelset operation.
 */
int
sigdelset(
	sigset_t *set,
	int signo)
{
	/* Handles a failed sigset signo operation. */
	if (set == NULL || !sigset_signo(signo)) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	*set &= ~((sigset_t)1ULL << ((unsigned)signo - 1U));
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the sigismember operation.
 */
int
sigismember(
	const sigset_t *set,
	int signo)
{
	/* Handles a failed sigset signo operation. */
	if (set == NULL || !sigset_signo(signo)) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Returns the computed result. */
	return (*set & ((sigset_t)1ULL << ((unsigned)signo - 1U))) != 0;
}

/*
 * Implements the sigaltstack operation.
 */
int
sigaltstack(
	const stack_t *n,
	stack_t *o)
{
	struct sigaltstack_record in, out;
	intptr_t r;

	memset(&in, 0, sizeof(in));
	memset(&out, 0, sizeof(out));

	/* Handles the n availability. */
	if (n != NULL) {
		in.ss_sp = (uapi_ptr_t)(uintptr_t)n->ss_sp;
		in.ss_size = n->ss_size;
		in.ss_flags = n->ss_flags;
	}
	r = call(KERN_SYS_sigaltstack, n != NULL ? (uintptr_t)&in : 0,
		 o != NULL ? (uintptr_t)&out : 0, 0);

	/* Handles the o availability. */
	if (r == 0 && o != NULL) {
		o->ss_sp = (void *)(uintptr_t)out.ss_sp;
		o->ss_size = (size_t)out.ss_size;
		o->ss_flags = out.ss_flags;
	}

	/* Returns the computed result. */
	return (int)r;
}

/*
 * Implements the sigtimedwait operation.
 */
int
sigtimedwait(
	const sigset_t *set,
	siginfo_t *information,
	const struct timespec *timeout)
{
	int function_result;
	sigset_t copy;

	/* Handles the set availability. */
	if (set == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	copy = *set & PUBLIC_SIGNAL_MASK;

	/* Handles the copy condition. */
	if (copy == 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_sigtimedwait, (uintptr_t)&copy,
			 (uintptr_t)information, (uintptr_t)timeout);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the sigwaitinfo operation.
 */
int
sigwaitinfo(
	const sigset_t *s,
	siginfo_t *i)
{
	int function_result;

	/* Obtains the sigtimedwait result. */
	function_result = sigtimedwait(s, i, NULL);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the sigwait operation.
 */
int
sigwait(
	const sigset_t *s,
	int *n)
{
	int r;

	/* Handles the n availability. */
	if (n == NULL) {
		errno = EINVAL;

		/* Returns the computed result. */
		return EINVAL;
	}
	r = sigtimedwait(s, NULL, NULL);

	/* Handles the r condition. */
	if (r < 0)
		return errno;
	*n = r;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the sigqueue operation.
 */
int
sigqueue(
	pid_t pid,
	int signo,
	const union sigval value)
{
	int function_result;

	/*
 * Like kill(pid, 0), signo zero performs existence and permission
	 * checking without queuing a signal. */
	if (signo < 0 || signo > SIGRTMAX) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Computes the function result. */
	function_result = (int)call(KERN_SYS_sigqueue, pid, signo, __libc_sigval_word(value));

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the raise operation.
 */
int
raise(
	int n)
{
	int error;

	/* raise targets this thread, even in a multithreaded process. */
	error = pthread_kill(pthread_self(), n);
	if (error != 0) {
		errno = error;
		return -1;
	}
	return 0;
}

/*
 * Implements the sig2str operation.
 */
int
sig2str(
	int number,
	char *name)
{
	unsigned i;

	/* Process each remaining element. */
	for (i = 0; i < sizeof(signal_names) / sizeof(signal_names[0]); i++) {
		/* Handles the signal names condition. */
		if (signal_names[i].number == number) {
			strcpy(name, signal_names[i].name);

			/* Reports successful completion. */
			return 0;
		}
	}

	/* Handles the number condition. */
	if (number >= SIGRTMIN && number <= SIGRTMAX) {
		/* Handles the number condition. */
		if (number == SIGRTMIN)
			strcpy(name, "RTMIN");
		else
			(void)snprintf(name, SIG2STR_MAX, "RTMIN+%d",
				       number - SIGRTMIN);

		/* Reports successful completion. */
		return 0;
	}

	/* Reports operation failure. */
	return -1;
}

/*
 * Implements the str2sig operation.
 */
int
str2sig(
	const char *restrict name,
	int *restrict number)
{
	unsigned i;
	int offset;

	/* Handles a failed decimal signal operation. */
	if (decimal_signal(name, number) == 0)
		return 0;

	/* Process each remaining element. */
	for (i = 0; i < sizeof(signal_names) / sizeof(signal_names[0]); i++) {
		/* Selects the matching value. */
		if (!strcmp(name, signal_names[i].name)) {
			*number = signal_names[i].number;
			/* Reports successful completion. */
			return 0;
		}
	}

	/* Selects the matching value. */
	if (!strcmp(name, "POLL")) {
		*number = SIGPOLL;
		/* Reports successful completion. */
		return 0;
	}

	/* Selects the matching value. */
	if (!strcmp(name, "RTMIN")) {
		*number = SIGRTMIN;
		/* Reports successful completion. */
		return 0;
	}

	/* Selects the matching value. */
	if (!strcmp(name, "RTMAX")) {
		*number = SIGRTMAX;
		/* Reports successful completion. */
		return 0;
	}

	/* Handles a failed realtime offset operation. */
	if (realtime_offset(name, "RTMIN+", &offset) == 0) {
		*number = SIGRTMIN + offset;
		/* Reports successful completion. */
		return 0;
	}

	/* Handles a failed realtime offset operation. */
	if (realtime_offset(name, "RTMAX-", &offset) == 0) {
		*number = SIGRTMAX - offset;
		/* Reports successful completion. */
		return 0;
	}

	/* Reports operation failure. */
	return -1;
}

/*
 * Implements the psignal operation.
 */
void
psignal(
	int number,
	const char *prefix)
{
	/* Handles the prefix availability. */
	if (prefix != NULL && *prefix != '\0')
		fprintf(stderr, "%s: %s\n", prefix, signal_description(number));
	else
		fprintf(stderr, "%s\n", signal_description(number));
}

/*
 * Implements the psiginfo operation.
 */
void
psiginfo(
	const siginfo_t *information,
	const char *prefix)
{
	/* Handles the information availability. */
	if (information == NULL) {
		errno = EINVAL;

		/* Returns the computed result. */
		return;
	}
	psignal(information->si_signo, prefix);
}

/*
 * Implements the abort operation.
 */
void
abort(
	void)
{
	(void)raise(SIGABRT);
	_exit(128 + SIGABRT);
}

/* Supports the public signal valid operation. */
static int
public_signal_valid(
	int signo)
{
	/* Returns the computed result. */
	return signo > 0 && signo <= SIGRTMAX;
}

/* Supports the call operation. */
static intptr_t
call(
	uint32_t n,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c)
{
	intptr_t r;

	r = __syscall6(n, a, b, c, 0, 0, 0);

	/* Handles the r condition. */
	if (r < 0) {
		errno = (int)-r;

		/* Reports operation failure. */
		return -1;
	}

	/* Returns the computed result. */
	return r;
}

/* Supports the sigset signo operation. */
static int
sigset_signo(
	int signo)
{
	int function_result;

	/* Obtains the public signal valid result. */
	function_result = public_signal_valid(signo);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the decimal signal operation. */
static int
decimal_signal(
	const char *name,
	int *number)
{
	unsigned value;
	const char *cursor;

	value = 0;

	/* Validates the current name. */
	if (name[0] == '\0')
		return -1;

	/* Process each element required by the operation. */
	for (cursor = name; *cursor != '\0'; cursor++) {
		/* Checks the current cursor position. */
		if (*cursor < '0' || *cursor > '9')
			return -1;
		value = value * 10U + (unsigned)(*cursor - '0');

		/* Validates the current value. */
		if (value > SIGRTMAX)
			return -1;
	}

	/* Validates the current value. */
	if (value == 0)
		return -1;
	*number = (int)value;
	/* Reports successful completion. */
	return 0;
}

/* Supports the realtime offset operation. */
static int
realtime_offset(
	const char *name,
	const char *prefix,
	int *offset)
{
	unsigned value;
	const char *cursor;

	value = 0;

	/* Selects the matching prefix. */
	if (strncmp(name, prefix, 6) != 0 || name[6] == '\0')
		return -1;

	/* Process each element required by the operation. */
	for (cursor = name + 6; *cursor != '\0'; cursor++) {
		/* Checks the current cursor position. */
		if (*cursor < '0' || *cursor > '9')
			return -1;
		value = value * 10U + (unsigned)(*cursor - '0');

		/* Validates the current value. */
		if (value > (unsigned)(SIGRTMAX - SIGRTMIN))
			return -1;
	}
	*offset = (int)value;
	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the strsignal operation.
 *
 * Returns the sentence that describes a signal.  The string belongs to the
 * library and the caller does not free it; the same description is what
 * psignal writes, so a program that prints one and a program that prints
 * the other say the same thing about the same signal.
 */
char *
strsignal(
	int number)
{
	/*
	 * The description is a string literal, and the interface is not
	 * const, because it was settled before the qualifier existed.  A
	 * caller that writes through it has no right to.
	 */
	return (char *)signal_description(number);
}

/* Supports the signal description operation. */
static const char *
signal_description(
	int number)
{
	/* Dispatch the selected operation case. */
	switch (number) {
	case SIGHUP:
		/* Returns the computed result. */
		return "Hangup";
	case SIGINT:
		/* Returns the computed result. */
		return "Interrupt";
	case SIGQUIT:
		/* Returns the computed result. */
		return "Quit";
	case SIGILL:
		/* Returns the computed result. */
		return "Illegal instruction";
	case SIGABRT:
		/* Returns the computed result. */
		return "Aborted";
	case SIGFPE:
		/* Returns the computed result. */
		return "Arithmetic exception";
	case SIGKILL:
		/* Returns the computed result. */
		return "Killed";
	case SIGSEGV:
		/* Returns the computed result. */
		return "Segmentation fault";
	case SIGPIPE:
		/* Returns the computed result. */
		return "Broken pipe";
	case SIGALRM:
		/* Returns the computed result. */
		return "Alarm clock";
	case SIGTERM:
		/* Returns the computed result. */
		return "Terminated";
	case SIGCHLD:
		/* Returns the computed result. */
		return "Child status changed";
	case SIGCONT:
		/* Returns the computed result. */
		return "Continued";
	case SIGSTOP:
		/* Returns the computed result. */
		return "Stopped";
	case SIGTSTP:
		/* Returns the computed result. */
		return "Stopped (tty)";
	case SIGTTIN:
		/* Returns the computed result. */
		return "Stopped (tty input)";
	case SIGTTOU:
		/* Returns the computed result. */
		return "Stopped (tty output)";
	case SIGURG:
		/* Returns the computed result. */
		return "Urgent I/O condition";
	case SIGWINCH:
		/* Returns the computed result. */
		return "Window size changed";
	case SIGIO:
		/* Returns the computed result. */
		return "I/O possible";
	case SIGXCPU:
		/* Returns the computed result. */
		return "CPU time limit exceeded";
	case SIGXFSZ:
		/* Returns the computed result. */
		return "File size limit exceeded";
	case SIGBUS:
		/* Returns the computed result. */
		return "Bus error";
	case SIGTRAP:
		/* Returns the computed result. */
		return "Trace trap";
	default:
		/* Returns the computed result. */
		return "Unknown signal";
	}
}
