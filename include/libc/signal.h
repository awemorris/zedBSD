/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_SIGNAL_H
#define LIBC_SIGNAL_H

#ifdef __cplusplus
extern "C" {
#endif

#include <features.h>
#include <uapi/signal.h>
#include <sys/types.h>
#include <time.h>

#define SIG_ERR ((sighandler_t) - 1)
#define SIG_HOLD ((sighandler_t)2)
#define SIG2STR_MAX 32

/* Additional si_code values for SIGILL, SIGFPE, and SIGBUS. */
#define ILL_ILLOPN 2
#define ILL_ILLADR 3
#define ILL_ILLTRP 4
#define ILL_PRVOPC 5
#define ILL_PRVREG 6
#define ILL_COPROC 7
#define ILL_BADSTK 8

#define FPE_INTOVF 2
#define FPE_FLTDIV 3
#define FPE_FLTOVF 4
#define FPE_FLTUND 5
#define FPE_FLTRES 6
#define FPE_FLTINV 7
#define FPE_FLTSUB 8

#define BUS_OBJERR 3

typedef void (*sighandler_t)(int);
typedef int sig_atomic_t;
typedef void (*siginfo_handler_t)(int, siginfo_t *, void *);
typedef struct {
	void *ss_sp;
	size_t ss_size;
	int ss_flags;
} stack_t;

/*
 * The context a signal handler is given as its third argument.  The layout
 * is the kernel's (struct uapi_ucontext); uc_link takes eight bytes on
 * every target.
 */
typedef struct ucontext {
	uint64_t uc_flags;
#if defined(__LP64__)
	struct ucontext *uc_link;
#elif defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	uint32_t uc_link_reserved;
	struct ucontext *uc_link;
#else
	struct ucontext *uc_link;
	uint32_t uc_link_reserved;
#endif
	sigset_t uc_sigmask;
	mcontext_t uc_mcontext;
	stack_t uc_stack;
#if !defined(__LP64__)
	int32_t uc_stack_reserved[3];
#endif
	uint64_t uc_reserved[2];
} ucontext_t;

#ifndef __cplusplus
__extension__ _Static_assert(
	sizeof(ucontext_t) == sizeof(struct uapi_ucontext),
	"ucontext_t must have the size of the kernel context");
#if defined(__LP64__)
__extension__ _Static_assert(
	offsetof(ucontext_t, uc_link) == offsetof(struct uapi_ucontext, uc_link),
	"ucontext_t uc_link must be where the kernel puts it");
#elif defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
__extension__ _Static_assert(
	offsetof(ucontext_t, uc_link) == offsetof(struct uapi_ucontext, uc_link) + 4U,
	"ucontext_t uc_link must be where the kernel puts it");
#else
__extension__ _Static_assert(
	offsetof(ucontext_t, uc_link) == offsetof(struct uapi_ucontext, uc_link),
	"ucontext_t uc_link must be where the kernel puts it");
#endif
__extension__ _Static_assert(
	offsetof(ucontext_t, uc_sigmask) == offsetof(struct uapi_ucontext, uc_sigmask),
	"ucontext_t uc_sigmask must be where the kernel puts it");
__extension__ _Static_assert(
	offsetof(ucontext_t, uc_mcontext) == offsetof(struct uapi_ucontext, uc_mcontext),
	"ucontext_t uc_mcontext must be where the kernel puts it");
__extension__ _Static_assert(
	offsetof(ucontext_t, uc_stack) == offsetof(struct uapi_ucontext, uc_stack),
	"ucontext_t uc_stack must be where the kernel puts it");
__extension__ _Static_assert(
	offsetof(ucontext_t, uc_reserved) == offsetof(struct uapi_ucontext, uc_reserved),
	"ucontext_t uc_reserved must be where the kernel puts it");
#if !defined(__LP64__)
__extension__ _Static_assert(
	offsetof(ucontext_t, uc_stack_reserved) + sizeof(int32_t[3]) ==
	offsetof(ucontext_t, uc_reserved),
	"ucontext_t uc_stack padding must reach uc_reserved");
#endif
#endif

int sig2str(int signal_number, char *name);
int str2sig(const char *__restrict name, int *__restrict signal_number);
int sigaction(int, const struct sigaction *, struct sigaction *);
int sigprocmask(int, const sigset_t *, sigset_t *);
int sigpending(sigset_t *);
int sigsuspend(const sigset_t *);
int kill(pid_t, int);
sighandler_t signal(int, sighandler_t);
int sigemptyset(sigset_t *);
int sigfillset(sigset_t *);
int sigaddset(sigset_t *, int);
int sigdelset(sigset_t *, int);
int sigismember(const sigset_t *, int);
int sigaltstack(const stack_t *, stack_t *);
int sigtimedwait(const sigset_t *, siginfo_t *, const struct timespec *);
int sigwaitinfo(const sigset_t *, siginfo_t *);
int sigwait(const sigset_t *, int *);
int sigqueue(pid_t, int, const union sigval);
int raise(int);
void psignal(int, const char *);
void psiginfo(const siginfo_t *, const char *);
void abort(void) __attribute__((__noreturn__));
int killpg(pid_t, int);
/* Signals to and the signal mask of a thread, which POSIX declares here as well as in <pthread.h>. */
int pthread_kill(pthread_t, int);
int pthread_sigmask(int, const sigset_t *, sigset_t *);

#if __KERN_LEGACY_VISIBLE
int sighold(int);
int sigignore(int);
int siginterrupt(int, int);
int sigpause(int);
int sigrelse(int);
sighandler_t sigset(int, sighandler_t);
#endif

#ifdef __cplusplus
}
#endif

#endif
