/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host program that runs the whole run-time loader, from rtld_main() on.
 * tests/rtld-startup-host-test.sh builds it, links the objects it loads, and
 * holds the expected answers.
 *
 *   rtld-startup INTERPRETER MAIN COMMAND...
 *
 * INTERPRETER is a shared object that stands for the loader's own file.  Its
 * __tls_get_addr, hook and dlsym jump to the addresses in the words its ELF entry
 * names, which are filled in with the functions of the loader under test and of
 * this program.
 * MAIN is the program, whose entry is never reached.  The loader sees
 * TEST_PRELOAD and TEST_LIBRARY_PATH as LD_PRELOAD and LD_LIBRARY_PATH.  Each
 * command writes one word:
 *
 *   list      the loaded objects in the order of their places, by their letters
 *   scope     the objects of the global scope in their order, by their letters,
 *             the loader itself as "!" (the program has none)
 *   get       what get() returns, looked up as in the program
 *   d         the value of foo, looked up with RTLD_DEFAULT
 *   p         the value of foo, looked up in the program's handle
 *   oNAME     opens NAME with dlopen(); "none" when that fails
 *   ONAME     the same with RTLD_GLOBAL
 *   nNAME     the same with RTLD_NOLOAD
 *   NNAME     the same with RTLD_NOLOAD and RTLD_GLOBAL
 *   gN        what get() returns, looked up in the Nth object opened, from 0
 *   fN        the value of foo, looked up there
 *   cN        closes it
 *   vN        the value of the foo of version V1, looked up with dlvsym() in
 *             the Nth object opened
 *   aN        the value of the foo that ask() of the Nth object opened finds:
 *             ask() hands RTLD_DEFAULT to dlsym() from inside its library
 *   rN        N rounds in which two threads open libt.so and libu.so at once,
 *             which both need libs.so
 *   TN        three threads throw C++ exceptions and catch them while a fourth
 *             opens and closes libs.so: two throw N each from libu.so through
 *             libt.so, which stay open, and one opens libv.so N/8 times, throws
 *             in it and closes it, and its constructor and its destructor throw
 *             too.  The unwinder's look at the objects sleeps now and then, so
 *             that another thread may unload one.  Writes "caught" when every exception was, the numbers when
 *             not.  libr.so is the C++ runtime they all need; it counts
 *   kNAME     opens NAME and closes it again, 20 times; "cycled" when every
 *             open worked, "none" when every one failed, "mixed" otherwise
 *   m         "same" when the process maps as many pages as at the last m,
 *             "changed" otherwise
 *   hide      renames lib1.so in the directory of the libraries to lib1.so.old
 *   show      renames it back
 *   swap      renames lib1.so to lib1.so.old and lib1.so.new, another file of
 *             the same name, to lib1.so
 *   unswap    renames both back
 *
 * The last four write "done", or "failed" when a rename did not work.
 *
 *   e         the message of dlerror(), or "-" when there is none
 *   FN        makes the Nth mmap the loader asks for from now on fail, once,
 *             and writes "set"
 *   bN        "elf" when the base dladdr() gives for the get() of the Nth
 *             object opened holds its ELF header, "lost" otherwise
 *   hN        holds the Nth object opened, as the C library does for a
 *             thread-local destructor; "held", or "none" when nothing has
 *             to be released
 *   uN        releases the Nth hold, from 0, of hN or of hook("^");
 *             "dropped"
 *   sN        remembers the stop() of the Nth object opened as an exit handler
 *             of the C library; "stop", or "none" without one
 *   x         runs that handler as exit() does before it asks the loader for
 *             the destructors; "exited"
 *   w         a thread releases every hold and ends; "ended"
 *   tNNAME    a thread that called the get() of the Nth object opened, and so
 *             has a block of its thread-local storage, has ended and is freed.
 *             As soon as the loader's lock is free with the thread off its
 *             list, that object is closed and NAME opened, as another thread
 *             may do then.  Writes "whole" when all of the block and nothing
 *             else was unmapped, "part" or "more" when not, and "other" when
 *             NAME did not take over the module number
 *
 * A constructor or destructor of some objects calls hook(), which opens a
 * library by name and closes it; "+" is written when both worked, "?" when one
 * did not.  Given an empty name, hook() writes the foo of the global scope
 * instead, as p does; given "~", it closes the first object opened; given "^",
 * it holds the object that called it, and writes "+", or "?" when nothing was
 * held; given "!", as the stop() of a library calls it, it has a thread release
 * every hold and end, waits for it and writes "+", or "itself" when that very
 * thread called it; given "%", as a __cxa_finalize() calls it, it runs the exit
 * handler sN remembered, once.
 *
 * The constructor of a scripted object, libX.so, calls hook("#X"), and its
 * destructor hook("~X"); both carry out what TEST_SCRIPT says for them.  A
 * script is a list of parts "A:ops" joined by ";".  A names who carries the ops
 * out: m for the program after its start, 1 to 4 for a thread, X for the
 * constructor of libX.so and the capital X for its destructor.  Once m has done
 * its part, "end " is written.  The ops:
 *
 *   oX        opens libX.so and writes "AX-early:Y " for each library Y of its
 *             group whose constructor has not ended
 *   OX        opens libX.so without looking
 *   P         opens the program itself
 *   kX        opens libX.so, looks foo up in it and closes it
 *   tN, jN    starts thread N, and waits for it to end
 *   W         waits until a thread waits for a constructor to end
 *   iX        waits until the constructor of libX.so has started
 *   dX        waits until the destructor of libX.so has started
 *   nX        writes "unfinished:X " unless the constructor of libX.so ended
 *   h         holds the thread until the process ends
 *   z         sleeps a short while
 *   f         forks; the child goes on, and the parent waits for it, writes
 *             "parent" and ends
 *   F         forks; the child goes on, and the parent waits for it, writes
 *             "parent " and goes on too
 *   x         writes "exit", runs the destructors and ends the process
 *
 * A wait that does not come within two seconds writes "timeout ".  A
 * constructor that starts twice writes "twice:X ", and a broken list of
 * initialized objects "list-broken ".
 *
 * The destructors run at the end, as at the end of a process.  An object's
 * letter is the character after "lib" in its file name.  The objects themselves
 * write a letter to descriptor 3 when their constructor runs and another when
 * their destructor does.
 *
 * The loader's source is included and its system calls are carried out by the
 * host's kernel.  The loader makes its own control block the thread's, so
 * nothing of the host's C library may run after rtld_main().
 */

#include "src/rtld/rtld.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The numbers of the host's system calls. */
#define HOST_SYS_WRITE		1
#define HOST_SYS_OPEN		2
#define HOST_SYS_CLOSE		3
#define HOST_SYS_FSTAT		5
#define HOST_SYS_MMAP		9
#define HOST_SYS_MPROTECT	10
#define HOST_SYS_MUNMAP		11
#define HOST_SYS_PREAD		17
#define HOST_SYS_SCHED_YIELD	24
#define HOST_SYS_NANOSLEEP	35
#define HOST_SYS_CLONE		56
#define HOST_SYS_FORK		57
#define HOST_SYS_EXIT		60
#define HOST_SYS_WAIT4		61
#define HOST_SYS_ARCH_PRCTL	158
#define HOST_SYS_GETTID		186
#define HOST_SYS_FUTEX		202
#define HOST_SYS_GETCWD		79
#define HOST_SYS_RENAME		82
#define HOST_SYS_EXIT_GROUP	231

/* The host's private futex operations, and the most one wake may ask for. */
#define HOST_FUTEX_WAIT_PRIVATE	128
#define HOST_FUTEX_WAKE_PRIVATE	129
#define HOST_FUTEX_WAKE_MAX	0x7fffffffUL

/*
 * The flags of the host's clone() that make a thread of the process: VM, FS,
 * FILES, SIGHAND, THREAD, SYSVSEM and SETTLS.
 */
#define HOST_CLONE_THREAD	0x000d0f00UL

/* The host's mmap() flags. */
#define HOST_MAP_SHARED		0x01
#define HOST_MAP_PRIVATE	0x02
#define HOST_MAP_FIXED		0x10
#define HOST_MAP_ANONYMOUS	0x20
#define HOST_MAP_NOREPLACE	0x100000

/* The host's requests for the thread pointer. */
#define HOST_ARCH_SET_FS	0x1002
#define HOST_ARCH_GET_FS	0x1003
#define HOST_ENOENT		2
#define HOST_ENOMEM		12

/* The threads a script may start, numbered from 1, and the room of each stack. */
#define TEST_THREADS		4
#define TEST_STACK_SIZE		(128U * 1024U)

/* How many times a script's wait looks, 20 microseconds apart: two seconds. */
#define TEST_WAIT_LOOKS		100000

/* The words of the host's struct stat that hold the identity and the size. */
#define HOST_STAT_WORDS		40
#define HOST_STAT_DEVICE	0
#define HOST_STAT_INODE		1
#define HOST_STAT_SIZE		6

/* The most objects one run opens. */
#define TEST_HANDLES_MAX	48

/* How many times the command kNAME opens and closes. */
#define TEST_CYCLES		20U

/* The room of the program and of the interpreter, larger than either. */
#define TEST_IMAGE_SIZE		(1024U * 1024U)

/* What dlopen() returned, in the order of the commands. */
static void *test_handles[TEST_HANDLES_MAX];

/* How many of test_handles are filled. */
static unsigned test_handle_count;

/*
 * What object_hold() of the loader answered, in the order of the holds taken,
 * NULL where nothing had to be released.  uN gives them back.
 */
static void *test_holds[TEST_HANDLES_MAX];

/* How many of test_holds are filled. */
static unsigned test_hold_count;

/* The exit handler of the script's library, until it runs. */
static void (*test_exit_handler)(void);

/*
 * Set while the thread to start releases the holds instead of a script, and the
 * number of that thread once it runs.
 */
static unsigned test_releasing;
static uintptr_t test_releasing_thread;

/*
 * The control block of the thread that tNNAME frees, NULL once the other thread
 * has had its turn, with the number and the name that thread works on.
 */
static struct __rtld_tcb *test_freed_thread;
static unsigned test_freed_number;
static const char *test_freed_name;

/* Where the block of that thread is mapped, 0 once it is unmapped, and the bytes unmapped there. */
static uintptr_t test_block_mapping;
static uintptr_t test_block_unmapped;

/* How many mmaps are left up to the one that FN makes fail, 0 when none. */
static unsigned test_mmap_countdown;

/*
 * The first thread pointer the loader set, zero before it does: until then a
 * thread has none, and after it each thread reads its own.
 */
static uintptr_t test_thread_pointer;

/* The script of TEST_SCRIPT, NULL without one. */
static const char *test_script;

/* The path of the program, and the directory of TEST_LIBRARY_PATH. */
static const char *test_program;
static const char *test_directory;

/* How often each constructor started, and whether it ended, by its letter. */
static unsigned test_started[256];
static unsigned test_ended[256];

/* How often each destructor started, by its letter. */
static unsigned test_destroyed[256];

/* The stacks of the threads, and whether each has ended its part. */
static unsigned char test_stacks[TEST_THREADS + 1][TEST_STACK_SIZE] __attribute__((aligned(64)));
static unsigned test_thread_ended[TEST_THREADS + 1];

/*
 * The rounds of the command rN, zero outside it.  The main thread names the
 * round in test_turn, and the two threads count themselves in test_ready
 * before it and in test_done after it.  test_early counts the dlopen()s that
 * came back before the constructor of libs.so had ended.
 */
static unsigned test_rounds;
static unsigned test_turn;
static unsigned test_ready;
static unsigned test_done;
static unsigned test_early;
static void *test_round_handles[2];
static char test_round_paths[2][RTLD_PATH_MAX];

/*
 * The exceptions each thread of the command TN throws, zero outside it, and the
 * function of the library that stays open, which throws and catches one.
 */
static unsigned test_throws;
static int (*test_throw_function)(int value);

/* The threads of that command that have thrown all theirs, and the calls that failed. */
static unsigned test_throwers_ended;
static unsigned test_throw_failures;

/* What the unwinder asked to be called with, while test_look_visit() stands between. */
struct test_look {
	int (*callback)(struct dl_phdr_info *, size_t, void *);
	void *argument;
};

/* Of how many looks at an object one sleeps, and the looks so far. */
#define TEST_LOOKS_A_SLEEP	64U
static unsigned test_looks;

/* Holds the program or the interpreter while its segments are copied. */
static unsigned char test_file[TEST_IMAGE_SIZE];

static intptr_t host_call(long number, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5);
static uintptr_t test_map_file(const char *path);
static void test_hook(const char *name);
static void *test_dlsym(void *value, const char *name);
static void test_command(const char *command);
static void *test_hold(const void *address);
static void test_hold_handle(void *value);
static void test_remember_stop(void *value);
static void test_run_exit_handler(void);
static void test_release_in_thread(void);
static void test_release_holds(void);
static void test_free_thread(unsigned number, const char *name);
static void test_replace_object(void);
static int test_open_flags(char command);
static void test_list(void);
static int test_visit(struct dl_phdr_info *info, size_t size, void *argument);
static void test_scope(void);
static void test_letter(const struct rtld_object *object);
static void test_get(void *handle);
static void test_foo(void *handle);
static void test_version(void *handle);
static void test_ask(void *handle);
static void test_base(void *handle);
static void test_value(const int *foo);
static void test_write(const char *text);
static void test_write_number(int number);
static void test_constructor(char letter);
static void test_destructor(char letter);
static void test_script_run(char actor);
static int test_script_argument(char op);
static void test_script_op(char actor, char op, char argument);
static void test_library_path(char letter, char path[RTLD_PATH_MAX]);
static void test_open_library(char actor, char letter, int look);
static void test_report_unfinished(char actor, char letter, const struct rtld_handle *handle);
static void test_close_library(char letter);
static char test_object_letter(const struct rtld_object *object);
static void test_event(const char *word, char letter);
static void test_spawn(unsigned number);
static void test_join(unsigned number);
static void test_fork(int goes_on);
static void test_wait_for_waiter(void);
static void test_wait_for_start(char letter);
static void test_wait_for_destructor(char letter);
static void test_cycle(const char *name);
static void test_mapped(void);
static int test_move_library(const char *command);
static int test_rename(const char *from, const char *to);
static void test_sleep(unsigned long microseconds);
static int test_list_whole(void);
static void test_stress(const char *count);
static void test_stress_thread(unsigned me);
static void test_throw(const char *count);
static int test_look_iterate(int (*callback)(struct dl_phdr_info *, size_t, void *), void *argument);
static int test_look_visit(struct dl_phdr_info *info, size_t size, void *argument);
static void test_throw_thread(unsigned long number);
static void test_throw_in_reloaded(void);
static void test_reload_until_thrown(void);
static long test_clone(unsigned long flags, void *stack, void *tls, unsigned long number);
void test_thread_entry(unsigned long number);

/*
 * Stands in for the assembly part of the loader; no test calls a descriptor.
 */
uintptr_t
d_tlsdesc_resolver(
	void)
{
	return 0;
}

/*
 * Carries out one of the loader's system calls with the host's kernel.
 */
intptr_t
rtld_syscall6(
	uint32_t number,
	uintptr_t a0,
	uintptr_t a1,
	uintptr_t a2,
	uintptr_t a3,
	uintptr_t a4,
	uintptr_t a5)
{
	static unsigned long host_status[HOST_STAT_WORDS];
	struct stat *status;
	uintptr_t flags;
	uintptr_t count;
	uintptr_t pointer;
	intptr_t answer;

	/* Each call the loader makes, with the host's number and flags. */
	switch (number) {
	case KERN_SYS_write:
		return host_call(HOST_SYS_WRITE, a0, a1, a2, 0, 0, 0);
	case KERN_SYS_exit:
		return host_call(HOST_SYS_EXIT_GROUP, a0, 0, 0, 0, 0, 0);
	case KERN_SYS_open:
		return host_call(HOST_SYS_OPEN, a0, 0, 0, 0, 0, 0);
	case KERN_SYS_close:
		return host_call(HOST_SYS_CLOSE, a0, 0, 0, 0, 0, 0);
	case KERN_SYS_pread:
		return host_call(HOST_SYS_PREAD, a0, a1, a2, a3, 0, 0);
	case KERN_SYS_munmap:
		/* Notes how much of the freed thread's block goes. */
		if (test_block_mapping != 0 && a0 == test_block_mapping) {
			test_block_mapping = 0;
			test_block_unmapped = a1;
		}

		return host_call(HOST_SYS_MUNMAP, a0, a1, 0, 0, 0, 0);
	case KERN_SYS_mprotect:
		return host_call(HOST_SYS_MPROTECT, a0, a1, a2, 0, 0, 0);
	case KERN_SYS_mmap:
		/* The call that FN asked to fail gets no memory, and only that one. */
		if (test_mmap_countdown != 0) {
			test_mmap_countdown--;
			if (test_mmap_countdown == 0)
				return -HOST_ENOMEM;
		}

		flags = 0;
		if ((a3 & MAP_SHARED) != 0)
			flags |= HOST_MAP_SHARED;
		if ((a3 & MAP_PRIVATE) != 0)
			flags |= HOST_MAP_PRIVATE;
		if ((a3 & MAP_FIXED) != 0)
			flags |= HOST_MAP_FIXED;
		if ((a3 & MAP_ANONYMOUS) != 0)
			flags |= HOST_MAP_ANONYMOUS;
		if ((a3 & MAP_FIXED_NOREPLACE) != 0)
			flags |= HOST_MAP_NOREPLACE;

		return host_call(HOST_SYS_MMAP, a0, a1, a2, flags, a4, a5);
	case KERN_SYS_fstat:
		answer = host_call(HOST_SYS_FSTAT, a0, (uintptr_t)host_status, 0, 0, 0, 0);
		if (answer < 0)
			return answer;

		/* The three members the loader reads. */
		status = (struct stat *)a1;
		rtld_memset(status, 0, sizeof(*status));
		status->st_dev = (dev_t)host_status[HOST_STAT_DEVICE];
		status->st_ino = (ino_t)host_status[HOST_STAT_INODE];
		status->st_size = (off_t)host_status[HOST_STAT_SIZE];

		return 0;
	case KERN_SYS_getcwd:
		return host_call(HOST_SYS_GETCWD, a0, a1, 0, 0, 0, 0);
	case KERN_SYS_readlinkat:
		/* The names stay as they were given. */
		return -HOST_ENOENT;
	case KERN_SYS_usync:
		/* The lock is free: another thread may take it before the caller goes on. */
		if (a1 == KERN_USYNC_WAKE && test_freed_thread != NULL && loader_lock_word == 0)
			test_replace_object();

		/* The loader's waits and wakes are the host's private futexes. */
		if (a1 == KERN_USYNC_WAKE) {
			count = a4;
			if (count > HOST_FUTEX_WAKE_MAX)
				count = HOST_FUTEX_WAKE_MAX;

			return host_call(HOST_SYS_FUTEX, a0, HOST_FUTEX_WAKE_PRIVATE, count, 0, 0, 0);
		}

		return host_call(HOST_SYS_FUTEX, a0, HOST_FUTEX_WAIT_PRIVATE, a2, 0, 0, 0);
	case KERN_SYS_thread_self:
		if (a0 == KERN_THREAD_SELF_GET_TLS) {
			/* None before the loader sets one, then the calling thread's own. */
			if (test_thread_pointer == 0)
				return 0;
			pointer = 0;
			(void)host_call(HOST_SYS_ARCH_PRCTL, HOST_ARCH_GET_FS, (uintptr_t)&pointer, 0, 0, 0, 0);
			return (intptr_t)pointer;
		}
		if (a0 == KERN_THREAD_SELF_SET_TLS) {
			test_thread_pointer = a1;
			return host_call(HOST_SYS_ARCH_PRCTL, HOST_ARCH_SET_FS, a1, 0, 0, 0, 0);
		}

		/* The thread's number. */
		return host_call(HOST_SYS_GETTID, 0, 0, 0, 0, 0, 0);
	default:
		break;
	}

	/* A call the loader is not known to make. */
	test_write("unexpected-system-call ");
	(void)host_call(HOST_SYS_EXIT_GROUP, 2, 0, 0, 0, 0, 0);
	return -1;
}

/*
 * Starts the program under the loader and carries out the commands.
 */
int
main(
	int argc,
	char **argv)
{
	static uintptr_t stack[32];
	static char preload[4096];
	static char library_list[4096];
	const char *setting;
	uintptr_t interpreter;
	uintptr_t program;
	uintptr_t *top;
	uintptr_t *words;
	Elf_Ehdr *header;
	int i;

	/* The two files every run has. */
	if (argc < 3) {
		fputs("usage: rtld-startup INTERPRETER MAIN COMMAND...\n", stderr);
		return 2;
	}
	interpreter = test_map_file(argv[1]);
	program = test_map_file(argv[2]);

	/* Leads the thread-local accesses of the libraries to the loader under test. */
	header = (Elf_Ehdr *)interpreter;
	words = (uintptr_t *)(interpreter + header->e_entry);
	words[0] = (uintptr_t)__tls_get_addr;

	/* Leads the calls of their constructors to this program. */
	words[1] = (uintptr_t)test_hook;

	/* Leads the dlsym() of the libraries to the loader, as the C library does. */
	words[2] = (uintptr_t)test_dlsym;

	/* The argument vector: the name of the program. */
	top = stack;
	*top++ = 1;
	*top++ = (uintptr_t)argv[2];
	*top++ = 0;

	/* What the scripted objects do, and what they need to know. */
	test_script = getenv("TEST_SCRIPT");
	test_directory = getenv("TEST_LIBRARY_PATH");
	test_program = argv[2];

	/* The environment: the two lists the loader reads. */
	setting = getenv("TEST_PRELOAD");
	if (setting != NULL) {
		snprintf(preload, sizeof(preload), "LD_PRELOAD=%s", setting);
		*top++ = (uintptr_t)preload;
	}
	setting = getenv("TEST_LIBRARY_PATH");
	if (setting != NULL) {
		snprintf(library_list, sizeof(library_list), "LD_LIBRARY_PATH=%s", setting);
		*top++ = (uintptr_t)library_list;
	}
	*top++ = 0;

	/* The auxiliary vector, which says where the kernel put the two files. */
	header = (Elf_Ehdr *)program;
	*top++ = AT_BASE;
	*top++ = interpreter;
	*top++ = AT_PHDR;
	*top++ = program + header->e_phoff;
	*top++ = AT_PHNUM;
	*top++ = header->e_phnum;
	*top++ = AT_PHENT;
	*top++ = sizeof(Elf_Phdr);
	*top++ = AT_ENTRY;
	*top++ = program + header->e_entry;
	*top++ = AT_EXECFN;
	*top++ = (uintptr_t)argv[2];
	*top++ = AT_NULL;
	*top++ = 0;

	/* Starts the program, up to where the kernel's entry leaves the loader. */
	(void)rtld_main(stack);

	/* Runs the constructors, which the C library asks for before main(). */
	__rtld_startup_init();

	/* Carries out the program's part of the script, then checks the list. */
	if (test_script != NULL) {
		test_script_run('m');
		if (!test_list_whole())
			test_write("list-broken ");
		test_write("end ");
	}

	/* Carries out the commands, one word each. */
	for (i = 3; i < argc; i++) {
		if (i > 3)
			test_write(" ");
		test_command(argv[i]);
	}
	test_write("\n");

	/* Runs the destructors, which the C library asks for at the end of exit(). */
	__rtld_process_fini();

	/* Ends without the host's C library, whose thread pointer is gone. */
	(void)host_call(HOST_SYS_EXIT_GROUP, 0, 0, 0, 0, 0, 0);
	return 0;
}

/* Makes one system call of the host's kernel. */
static intptr_t
host_call(
	long number,
	uintptr_t a0,
	uintptr_t a1,
	uintptr_t a2,
	uintptr_t a3,
	uintptr_t a4,
	uintptr_t a5)
{
	register uintptr_t r10 __asm__("r10") = a3;
	register uintptr_t r8 __asm__("r8") = a4;
	register uintptr_t r9 __asm__("r9") = a5;
	intptr_t answer;

	__asm__ volatile("syscall"
	    : "=a"(answer)
	    : "a"(number), "D"(a0), "S"(a1), "d"(a2), "r"(r10), "r"(r8), "r"(r9)
	    : "rcx", "r11", "memory");

	/* A failure is the negated error number, as the loader expects it. */
	return answer;
}

/* Copies the segments of a file to memory, as the kernel maps the program and the loader. */
static uintptr_t
test_map_file(
	const char *path)
{
	Elf_Ehdr *header;
	Elf_Phdr *phdr;
	intptr_t length;
	intptr_t base;
	intptr_t fd;
	int i;

	/* Reads the file whole. */
	fd = host_call(HOST_SYS_OPEN, (uintptr_t)path, 0, 0, 0, 0, 0);
	length = host_call(HOST_SYS_PREAD, (uintptr_t)fd, (uintptr_t)test_file, sizeof(test_file), 0, 0, 0);
	(void)host_call(HOST_SYS_CLOSE, (uintptr_t)fd, 0, 0, 0, 0, 0);
	if (length < (intptr_t)sizeof(Elf_Ehdr) || length == (intptr_t)sizeof(test_file)) {
		fprintf(stderr, "cannot read %s\n", path);
		exit(2);
	}

	/* Zeroed memory for the whole image, open to every use. */
	base = host_call(HOST_SYS_MMAP, 0, TEST_IMAGE_SIZE, 7, HOST_MAP_PRIVATE | HOST_MAP_ANONYMOUS, (uintptr_t)-1, 0);
	if (base < 0) {
		fputs("cannot map memory\n", stderr);
		exit(2);
	}

	/* Copies each load segment to its place. */
	header = (Elf_Ehdr *)test_file;
	phdr = (Elf_Phdr *)(test_file + header->e_phoff);
	for (i = 0; i < header->e_phnum; i++) {
		if (phdr[i].p_type == PT_LOAD)
			memcpy((char *)base + phdr[i].p_vaddr, test_file + phdr[i].p_offset, (size_t)phdr[i].p_filesz);
	}

	/* The image's base. */
	return (uintptr_t)base;
}

/*
 * Opens a library and closes it again, as a constructor of another object may.
 * It writes to the standard output what a command of the program would.
 */
static void
test_hook(
	const char *name)
{
	void *handle;
	void *program;
	int closed;

	/* A destructor closes the first object the program opened. */
	if (name[0] == '~' && name[1] == '\0') {
		closed = __rtld_dlclose(test_handles[0]);
		if (closed != 0) {
			test_write("?");
			return;
		}
		test_write("+");
		return;
	}

	/* A destructor holds its own object, as a thread-local one does. */
	if (name[0] == '^' && name[1] == '\0') {
		handle = test_hold(__builtin_return_address(0));
		if (handle == NULL) {
			test_write("?");
			return;
		}
		test_write("+");
		return;
	}

	/* A library's stop() ends its thread and waits for it. */
	if (name[0] == '!' && name[1] == '\0') {
		if (current_tid() == __atomic_load_n(&test_releasing_thread, __ATOMIC_SEQ_CST)) {
			test_write("itself");
			return;
		}
		test_release_in_thread();
		test_write("+");
		return;
	}

	/* The loader asks for the exit handlers of an object it unloads. */
	if (name[0] == '%' && name[1] == '\0') {
		test_run_exit_handler();
		return;
	}

	/* A scripted object's constructor or destructor. */
	if (name[0] == '#') {
		test_constructor(name[1]);
		return;
	} else if (name[0] == '~') {
		test_destructor(name[1]);
		return;
	}

	/* A destructor lists the objects, as an unwinder does for an exception thrown in it. */
	if (name[0] == ':') {
		(void)__rtld_dl_iterate_phdr(test_visit, NULL);
		return;
	}

	/* The global scope as the constructor sees it. */
	if (name[0] == '\0') {
		program = __rtld_dlopen(NULL, RTLD_NOW);
		test_foo(program);
		return;
	}

	/* Opens the library the constructor names. */
	handle = __rtld_dlopen(name, RTLD_NOW);
	if (handle == NULL) {
		test_write("?");
		return;
	}

	/* Closes it, which must not take the running object away. */
	closed = __rtld_dlclose(handle);
	if (closed != 0) {
		test_write("?");
		return;
	}
	test_write("+");
}

/*
 * What dlsym() of the C library does: hands the loader the address it was
 * called from.  The interpreter's dlsym jumps here, so the return address is
 * that of the library that called.
 */
static void *
test_dlsym(
	void *value,
	const char *name)
{
	const void *caller;
	void *answer;

	caller = __builtin_return_address(0);
	answer = __rtld_exports.dlsym_from(value, name, NULL, caller);

	/* The address of the definition, or NULL. */
	return answer;
}

/* Carries out one command and writes its word. */
static void
test_command(
	const char *command)
{
	unsigned number;
	unsigned countdown;
	unsigned i;
	const char *message;
	void *program;
	int flags;

	/* The commands without an argument. */
	if (rtld_strcmp(command, "list") == 0) {
		test_list();
		return;
	}
	if (rtld_strcmp(command, "scope") == 0) {
		test_scope();
		return;
	}
	if (rtld_strcmp(command, "get") == 0) {
		test_get(RTLD_DEFAULT);
		return;
	}
	if (rtld_strcmp(command, "d") == 0) {
		test_foo(RTLD_DEFAULT);
		return;
	}
	if (rtld_strcmp(command, "p") == 0) {
		program = __rtld_dlopen(NULL, RTLD_NOW);
		test_foo(program);
		return;
	}

	/* Changes which file a library's name names. */
	if (test_move_library(command))
		return;

	/* What dlerror() reports, or "-" when nothing failed. */
	if (rtld_strcmp(command, "e") == 0) {
		message = __rtld_dlerror();
		if (message == NULL)
			test_write("-");
		else
			test_write(message);
		return;
	}

	/* Makes a later mmap fail. */
	if (command[0] == 'F') {
		countdown = 0;
		for (i = 1; command[i] >= '0' && command[i] <= '9'; i++)
			countdown = countdown * 10U + (unsigned)(command[i] - '0');
		test_mmap_countdown = countdown;
		test_write("set");
		return;
	}

	/* The rounds of two threads that open at once. */
	if (command[0] == 'r') {
		test_stress(command + 1);
		return;
	}

	/* The threads that throw while another opens and closes. */
	if (command[0] == 'T') {
		test_throw(command + 1);
		return;
	}

	/* Opens and closes one object over and over. */
	if (command[0] == 'k') {
		test_cycle(command + 1);
		return;
	}

	/* Looks whether the mappings grew or shrank since the last look. */
	if (rtld_strcmp(command, "m") == 0) {
		test_mapped();
		return;
	}

	/* Runs the exit handler as exit() does, the objects still in place. */
	if (rtld_strcmp(command, "x") == 0) {
		test_run_exit_handler();
		test_write("exited");
		return;
	}

	/* The thread that has the holds ends by itself. */
	if (rtld_strcmp(command, "w") == 0) {
		test_release_in_thread();
		test_write("ended");
		return;
	}

	/* Releases a hold, counted apart from the opened objects. */
	if (command[0] == 'u') {
		number = (unsigned)(command[1] - '0');
		if (number >= test_hold_count) {
			test_write("bad-command");
			return;
		}
		__rtld_exports.object_drop(test_holds[number]);
		test_write("dropped");
		return;
	}

	/* Opens an object. */
	flags = test_open_flags(command[0]);
	if (flags != 0 && test_handle_count < TEST_HANDLES_MAX) {
		test_handles[test_handle_count] = __rtld_dlopen(command + 1, flags);
		if (test_handles[test_handle_count] == NULL)
			test_write("none");
		else
			test_write("open");
		test_handle_count++;
		return;
	}

	/* The commands on an object that was opened. */
	number = (unsigned)(command[1] - '0');
	if (number >= test_handle_count) {
		test_write("bad-command");
	} else if (command[0] == 't') {
		test_free_thread(number, command + 2);
	} else if (command[0] == 'h') {
		test_hold_handle(test_handles[number]);
	} else if (command[0] == 's') {
		test_remember_stop(test_handles[number]);
	} else if (command[0] == 'g') {
		test_get(test_handles[number]);
	} else if (command[0] == 'f') {
		test_foo(test_handles[number]);
	} else if (command[0] == 'v') {
		test_version(test_handles[number]);
	} else if (command[0] == 'a') {
		test_ask(test_handles[number]);
	} else if (command[0] == 'b') {
		test_base(test_handles[number]);
	} else if (command[0] == 'q') {
		/* Whether another dlopen() gave the same handle. */
		if (test_handles[number] == test_handles[(unsigned)(command[2] - '0')])
			test_write("same");
		else
			test_write("other");
	} else if (command[0] == 'c') {
		if (__rtld_dlclose(test_handles[number]) == 0)
			test_write("closed");
		else
			test_write("not-closed");
	} else {
		test_write("bad-command");
	}
}

/* Holds the object of an address and records what the loader answered. */
static void *
test_hold(
	const void *address)
{
	void *held;

	/* No room for another record: take no hold that could not be released. */
	if (test_hold_count >= TEST_HANDLES_MAX)
		return NULL;

	/* Asks the loader as the C library does, and keeps the answer. */
	held = __rtld_exports.object_hold(address);
	test_holds[test_hold_count] = held;
	test_hold_count++;

	/* What the loader answered. */
	return held;
}

/* Holds the object of an opened handle and writes the answer. */
static void
test_hold_handle(
	void *value)
{
	struct rtld_handle *handle;
	void *held;

	/* A handle that was not opened or is closed names no object. */
	handle = value;
	if (handle == NULL || handle->object == NULL) {
		test_write("bad-command");
		return;
	}

	/* The address is that of the object's ELF header. */
	held = test_hold((const void *)object_header_address(handle->object));
	if (held == NULL) {
		test_write("none");
		return;
	}
	test_write("held");
}

/* Remembers the stop() of an opened handle as an exit handler. */
static void
test_remember_stop(
	void *value)
{
	/* The handler is called later, when the handle may be closed. */
	test_exit_handler = (void (*)(void))(uintptr_t)__rtld_dlsym(value, "stop");
	if (test_exit_handler == NULL) {
		test_write("none");
		return;
	}
	test_write("stop");
}

/* Runs the remembered exit handler once, off the list before it is called. */
static void
test_run_exit_handler(
	void)
{
	void (*handler)(void);

	/* The thread that asks first takes it. */
	handler = __atomic_exchange_n(&test_exit_handler, NULL, __ATOMIC_SEQ_CST);
	if (handler != NULL)
		handler();
}

/* Has a thread release every hold, as one that ends does, and waits for it. */
static void
test_release_in_thread(
	void)
{
	__atomic_store_n(&test_releasing, 1U, __ATOMIC_SEQ_CST);
	test_spawn(1);
	test_join(1);
	__atomic_store_n(&test_releasing, 0U, __ATOMIC_SEQ_CST);
}

/* The body of that thread. */
static void
test_release_holds(
	void)
{
	unsigned i;

	/* A stop() that runs here would wait for this thread. */
	__atomic_store_n(&test_releasing_thread, current_tid(), __ATOMIC_SEQ_CST);

	/* Each hold once; NULL releases nothing. */
	for (i = 0; i < test_hold_count; i++) {
		__rtld_exports.object_drop(test_holds[i]);
		test_holds[i] = NULL;
	}
}

/* Frees a thread that has a block of an object's storage, and writes how much of it went. */
static void
test_free_thread(
	unsigned number,
	const char *name)
{
	struct rtld_tls_module *module;
	struct rtld_handle *handle;
	struct __rtld_tcb *value;
	uintptr_t own_pointer;
	uintptr_t mapped;
	uintptr_t id;
	int (*get)(void);
	int failed;

	/* The object's module, and a thread as the C library makes one. */
	handle = test_handles[number];
	get = (int (*)(void))__rtld_dlsym(handle, "get");
	failed = __rtld_thread_alloc(&test_freed_name, &value);
	if (get == NULL || failed || test_handle_count == TEST_HANDLES_MAX) {
		test_write("none");
		return;
	}
	id = handle->object->tls_module_id;
	module = tls_module_at(id);
	mapped = page_ceil(module->address_offset + module->memory_size);

	/* Calls get() as that thread, whose first access makes the block. */
	own_pointer = 0;
	(void)host_call(HOST_SYS_ARCH_PRCTL, HOST_ARCH_GET_FS, (uintptr_t)&own_pointer, 0, 0, 0, 0);
	(void)host_call(HOST_SYS_ARCH_PRCTL, HOST_ARCH_SET_FS, (uintptr_t)value, 0, 0, 0, 0);
	(void)get();
	(void)host_call(HOST_SYS_ARCH_PRCTL, HOST_ARCH_SET_FS, own_pointer, 0, 0, 0, 0);

	/* Frees it, with the other thread waiting for its turn. */
	test_freed_number = number;
	test_freed_name = name;
	test_freed_thread = (struct __rtld_tcb *)kern_tls_control_from_pointer((uintptr_t)value);
	test_block_mapping = (uintptr_t)test_freed_thread->dtv[id] - module->address_offset;
	test_block_unmapped = 0;
	__rtld_thread_free(value);

	/* The case is about a number that is given again. */
	handle = test_handles[test_handle_count - 1];
	if (handle == NULL || handle->object->tls_module_id != id) {
		test_write("other");
		return;
	}

	/* What was unmapped against what had been mapped. */
	if (test_block_unmapped < mapped)
		test_write("part");
	else if (test_block_unmapped > mapped)
		test_write("more");
	else
		test_write("whole");
}

/* Takes the turn of the other thread, once the freed thread is off the loader's list. */
static void
test_replace_object(
	void)
{
	struct __rtld_tcb *thread;

	/* While the thread is on the list its block goes with the object. */
	for (thread = rtld_threads; thread != NULL; thread = thread->rtld_next) {
		if (thread == test_freed_thread)
			return;
	}
	test_freed_thread = NULL;

	/* Closes the object and opens another, which gets the number of its module. */
	(void)__rtld_dlclose(test_handles[test_freed_number]);
	test_handles[test_handle_count] = __rtld_dlopen(test_freed_name, RTLD_NOW);
	test_handle_count++;
}

/* Gives the flags of dlopen() that a command asks for, or 0 when it opens nothing. */
static int
test_open_flags(
	char command)
{
	/* The capital letters add RTLD_GLOBAL, and n asks for RTLD_NOLOAD. */
	if (command == 'o')
		return RTLD_NOW;
	if (command == 'O')
		return RTLD_NOW | RTLD_GLOBAL;
	if (command == 'n')
		return RTLD_NOW | RTLD_NOLOAD;
	if (command == 'N')
		return RTLD_NOW | RTLD_NOLOAD | RTLD_GLOBAL;

	/* Not a command that opens. */
	return 0;
}

/* Writes the letters of the loaded objects in the order of their places. */
static void
test_list(
	void)
{
	struct rtld_object *object;
	unsigned i;

	for (i = 0; i < object_count; i++) {
		/* The libraries alone; the program and the loader have no letter. */
		object = object_at(i);
		if (!object->active || object == main_object || object == interpreter_object)
			continue;
		test_letter(object);
	}
}

/* Writes the letter of one object the loader reports, when it is one of the libraries. */
static int
test_visit(
	struct dl_phdr_info *info,
	size_t size,
	void *argument)
{
	const char *name;
	char letter[2];

	(void)size;
	(void)argument;

	/* The libraries are named lib and a letter; the program and the loader are not. */
	name = object_basename(info->dlpi_name);
	if (name[0] == 'l' && name[1] == 'i' && name[2] == 'b') {
		letter[0] = name[3];
		letter[1] = '\0';
		test_write(letter);
	}

	/* Goes on to the next object. */
	return 0;
}

/* Writes the letters of the global scope in its order. */
static void
test_scope(
	void)
{
	struct rtld_object *object;

	for (object = global_first; object != NULL; object = object->global_next) {
		/* The program has no letter. */
		if (object == main_object)
			continue;

		/* The loader does not belong in the list; it shows if it is there. */
		if (object == interpreter_object) {
			test_write("!");
			continue;
		}
		test_letter(object);
	}
}

/* Writes the letter of a library, the one after "lib" in its file name. */
static void
test_letter(
	const struct rtld_object *object)
{
	const char *name;
	char letter[2];

	name = object_basename(object->path);
	letter[0] = name[3];
	letter[1] = '\0';
	test_write(letter);
}

/* Calls the ask() a handle finds and writes the value of the foo it got. */
static void
test_ask(
	void *handle)
{
	const int *(*ask)(void *);
	const int *foo;

	*(void **)&ask = __rtld_dlsym(handle, "ask");
	if (ask == NULL) {
		test_write("no-ask");
		return;
	}

	foo = ask(RTLD_DEFAULT);
	test_value(foo);
}

/* Writes whether the base dladdr() gives for a handle's get() holds its ELF header. */
static void
test_base(
	void *handle)
{
	static const unsigned char magic[4] = { 0x7f, 'E', 'L', 'F' };
	const unsigned char *header;
	Dl_info information;
	void *get;
	unsigned i;
	int found;

	get = __rtld_dlsym(handle, "get");
	if (get == NULL) {
		test_write("none");
		return;
	}
	found = __rtld_dladdr(get, &information);
	if (!found) {
		test_write("lost");
		return;
	}

	/* The header begins with the four bytes every ELF file begins with. */
	header = information.dli_fbase;
	for (i = 0; i < 4U; i++) {
		if (header[i] != magic[i]) {
			test_write("lost");
			return;
		}
	}
	test_write("elf");
}

/* Calls the get() a lookup finds and writes what it returns. */
static void
test_get(
	void *handle)
{
	int (*get)(void);

	get = (int (*)(void))__rtld_dlsym(handle, "get");
	if (get == NULL)
		test_write("none");
	else
		test_write_number(get());
}

/* Writes the value of the foo a lookup finds. */
static void
test_foo(
	void *handle)
{
	const int *foo;

	foo = __rtld_dlsym(handle, "foo");
	test_value(foo);
}

/* Writes the value of the foo of version V1 that dlvsym() finds. */
static void
test_version(
	void *handle)
{
	const int *foo;

	foo = __rtld_dlvsym(handle, "foo", "V1");
	test_value(foo);
}

/* Writes what a foo holds, or "none" when there is none. */
static void
test_value(
	const int *foo)
{
	if (foo == NULL)
		test_write("none");
	else
		test_write_number(*foo);
}

/* Writes a text to the standard output. */
static void
test_write(
	const char *text)
{
	(void)host_call(HOST_SYS_WRITE, 1, (uintptr_t)text, rtld_strlen(text), 0, 0, 0);
}

/* Writes a number that is not negative. */
static void
test_write_number(
	int number)
{
	char text[16];
	char *start;

	/* The digits from the last one back. */
	start = text + sizeof(text) - 1;
	*start = '\0';
	do {
		start--;
		*start = (char)('0' + number % 10);
		number /= 10;
	} while (number != 0);
	test_write(start);
}

/*
 * The constructor of a scripted object: counts its start, carries its part of
 * the script out, then marks it ended.
 */
static void
test_constructor(
	char letter)
{
	unsigned before;

	/* A constructor runs once while its object stays loaded. */
	before = __atomic_fetch_add(&test_started[(unsigned char)letter], 1U, __ATOMIC_SEQ_CST);
	if (before != 0)
		test_event("twice:", letter);

	test_script_run(letter);

	/* The threads that opened the object may look for this now. */
	__atomic_store_n(&test_ended[(unsigned char)letter], 1U, __ATOMIC_SEQ_CST);
}

/* The destructor of a scripted object: carries out the part of its capital letter. */
static void
test_destructor(
	char letter)
{
	/* A thread may wait for the destructor to start. */
	__atomic_fetch_add(&test_destroyed[(unsigned char)letter], 1U, __ATOMIC_SEQ_CST);

	test_script_run((char)(letter - 'a' + 'A'));
}

/* Carries out the ops of the part of the script that names an actor. */
static void
test_script_run(
	char actor)
{
	const char *part;
	char op;
	char argument;
	int takes;

	/* Looks for the actor's part among those joined by ";". */
	part = test_script;
	while (part != NULL && *part != '\0') {
		/* The part starts with the actor and ":". */
		if (part[0] == actor && part[1] == ':')
			break;

		/* Passes over another actor's part and its ";". */
		while (*part != '\0' && *part != ';')
			part++;
		if (*part == ';')
			part++;
	}

	/* Nothing to do for an actor the script leaves out. */
	if (part == NULL || *part == '\0')
		return;

	/* Takes each op of the part in turn, with its argument when it has one. */
	for (part += 2; *part != '\0' && *part != ';'; part++) {
		/* An op that takes an argument has it next. */
		op = *part;
		argument = '\0';
		takes = test_script_argument(op);
		if (takes) {
			part++;
			argument = *part;
		}
		test_script_op(actor, op, argument);
	}
}

/* Whether an op is followed by a letter or a number. */
static int
test_script_argument(
	char op)
{
	/* Each op that names a library or a thread. */
	switch (op) {
	case 'o':
	case 'O':
	case 'k':
	case 't':
	case 'j':
	case 'i':
	case 'd':
	case 'n':
		return 1;
	default:
		break;
	}

	/* The others stand alone. */
	return 0;
}

/* Carries out one op of a script. */
static void
test_script_op(
	char actor,
	char op,
	char argument)
{
	unsigned ended;

	/* Each op the header lists. */
	switch (op) {
	case 'o':
		test_open_library(actor, argument, 1);
		break;
	case 'O':
		test_open_library(actor, argument, 0);
		break;
	case 'P':
		if (__rtld_dlopen(test_program, RTLD_NOW) == NULL)
			test_write("no-program ");
		break;
	case 'k':
		test_close_library(argument);
		break;
	case 't':
		test_spawn((unsigned)(argument - '0'));
		break;
	case 'j':
		test_join((unsigned)(argument - '0'));
		break;
	case 'W':
		test_wait_for_waiter();
		break;
	case 'i':
		test_wait_for_start(argument);
		break;
	case 'd':
		test_wait_for_destructor(argument);
		break;
	case 'n':
		ended = __atomic_load_n(&test_ended[(unsigned char)argument], __ATOMIC_SEQ_CST);
		if (!ended)
			test_event("unfinished:", argument);
		break;
	case 'h':
		/* Sleeps until the process ends. */
		for (;;)
			test_sleep(1000);
	case 'z':
		test_sleep(2000);
		break;
	case 'f':
		test_fork(0);
		break;
	case 'F':
		test_fork(1);
		break;
	case 'x':
		test_write("exit ");
		__rtld_process_fini();
		(void)host_call(HOST_SYS_EXIT_GROUP, 0, 0, 0, 0, 0, 0);
		break;
	default:
		test_write("bad-op ");
		break;
	}
}

/* Writes the path of libX.so in the directory of the libraries. */
static void
test_library_path(
	char letter,
	char path[RTLD_PATH_MAX])
{
	size_t length;

	/* The directory, then "/libX.so". */
	copy_path(path, test_directory);
	length = rtld_strlen(path);
	copy_path(path + length, "/libX.so");
	path[length + 4] = letter;
}

/* Opens a scripted library and, when asked, looks whether it is ready. */
static void
test_open_library(
	char actor,
	char letter,
	int look)
{
	char path[RTLD_PATH_MAX];
	struct rtld_handle *handle;

	/* Opens it as a program would. */
	test_library_path(letter, path);
	handle = __rtld_dlopen(path, RTLD_NOW);
	if (handle == NULL) {
		test_event("none:", letter);
		return;
	}

	/* What came back should be ready, unless the script allows otherwise. */
	if (look)
		test_report_unfinished(actor, letter, handle);
}

/* Writes each library of the group of a handle whose constructor has not ended. */
static void
test_report_unfinished(
	char actor,
	char letter,
	const struct rtld_handle *handle)
{
	struct rtld_object *member;
	char text[16];
	char other;
	unsigned ended;

	/* The walk of the group is the loader's, under its lock. */
	loader_lock();

	lookup_group(handle->object);
	for (member = handle->object; member != NULL; member = member->lookup_next) {
		/* The program and the loader have no constructor of the script. */
		other = test_object_letter(member);
		if (other == '\0')
			continue;
		ended = __atomic_load_n(&test_ended[(unsigned char)other], __ATOMIC_SEQ_CST);
		if (ended)
			continue;

		/* "AX-early:Y ", in one write. */
		text[0] = actor;
		text[1] = letter;
		rtld_memcpy(text + 2, "-early:", 7);
		text[9] = other;
		text[10] = ' ';
		text[11] = '\0';
		test_write(text);
	}

	loader_unlock();
}

/* Opens a library, looks a name up in it and closes it, as unrelated work. */
static void
test_close_library(
	char letter)
{
	char path[RTLD_PATH_MAX];
	void *handle;
	void *symbol;
	int closed;

	/* Opens it as a program would. */
	test_library_path(letter, path);
	handle = __rtld_dlopen(path, RTLD_NOW);
	if (handle == NULL) {
		test_event("none:", letter);
		return;
	}

	/* The lookup and the close must not wait either. */
	symbol = __rtld_dlsym(handle, "foo");
	if (symbol == NULL)
		test_write("no-symbol ");
	closed = __rtld_dlclose(handle);
	if (closed != 0)
		test_write("not-closed ");
}

/* The letter of a library, or zero for the program and the loader. */
static char
test_object_letter(
	const struct rtld_object *object)
{
	const char *name;

	/* "libX.so" alone has a letter. */
	name = object_basename(object->path);
	if (name[0] != 'l' || name[1] != 'i' || name[2] != 'b')
		return '\0';

	/* The letter after "lib". */
	return name[3];
}

/* Writes a word, a letter and a space, in one write. */
static void
test_event(
	const char *word,
	char letter)
{
	char text[24];
	size_t length;

	/* Puts the three together, then writes them. */
	length = rtld_strlen(word);
	rtld_memcpy(text, word, length);
	text[length] = letter;
	text[length + 1U] = ' ';
	text[length + 2U] = '\0';
	test_write(text);
}

/* Starts a thread with a TLS block of the loader. */
static void
test_spawn(
	unsigned number)
{
	struct __rtld_tcb *tls;
	long started;
	int failed;

	/* The thread's own TLS, as the C library asks the loader for it. */
	failed = __rtld_thread_alloc(NULL, &tls);
	if (failed != 0) {
		test_write("no-thread ");
		return;
	}

	/* Starts it on its stack, which it enters aligned. */
	__atomic_store_n(&test_thread_ended[number], 0U, __ATOMIC_SEQ_CST);
	started = test_clone(HOST_CLONE_THREAD, test_stacks[number] + TEST_STACK_SIZE - 64, tls, number);
	if (started < 0)
		test_write("no-thread ");
}

/* Waits until a thread has ended its part. */
static void
test_join(
	unsigned number)
{
	unsigned ended;

	/* The test's time limit ends a join that would never come back. */
	for (;;) {
		ended = __atomic_load_n(&test_thread_ended[number], __ATOMIC_SEQ_CST);
		if (ended)
			break;
		test_sleep(20);
	}
}

/*
 * Forks as the C library does.  The child goes on with the script; the parent
 * waits for it and writes "parent", then ends the process, or goes on too when
 * goes_on is set.
 */
static void
test_fork(
	int goes_on)
{
	unsigned status;
	intptr_t child;

	/* The loader is told of the fork on both sides. */
	__rtld_fork_prepare();
	child = host_call(HOST_SYS_FORK, 0, 0, 0, 0, 0, 0);
	if (child == 0) {
		__rtld_fork_child();
		return;
	}

	__rtld_fork_parent();

	/* A child that fails or runs out of time shows. */
	status = 0;
	(void)host_call(HOST_SYS_WAIT4, (uintptr_t)child, (uintptr_t)&status, 0, 0, 0, 0);
	if (status != 0)
		test_write("child-failed ");

	/* What the parent writes comes after all the child wrote. */
	test_write("parent");
	if (goes_on) {
		test_write(" ");
		return;
	}

	/* The threads of the parent, held ones among them, end with it. */
	(void)host_call(HOST_SYS_EXIT_GROUP, 0, 0, 0, 0, 0, 0);
}

/* Waits until the loader has a thread waiting for a constructor. */
static void
test_wait_for_waiter(
	void)
{
	void *first;
	int look;

	/* Looks at the loader's list of waiting threads. */
	for (look = 0; look < TEST_WAIT_LOOKS; look++) {
		/* A thread is on the list while it waits. */
		first = __atomic_load_n(&initialization_waiters, __ATOMIC_SEQ_CST);
		if (first != NULL)
			return;
		test_sleep(20);
	}
	test_write("timeout ");
}

/* Waits until the constructor of a library has started. */
static void
test_wait_for_start(
	char letter)
{
	unsigned started;
	int look;

	/* Looks at the count the constructor raises as it starts. */
	for (look = 0; look < TEST_WAIT_LOOKS; look++) {
		started = __atomic_load_n(&test_started[(unsigned char)letter], __ATOMIC_SEQ_CST);
		if (started != 0)
			return;
		test_sleep(20);
	}
	test_write("timeout ");
}

/* Waits until the destructor of a library has started. */
static void
test_wait_for_destructor(
	char letter)
{
	unsigned started;
	int look;

	/* Looks at the count the destructor raises as it starts. */
	for (look = 0; look < TEST_WAIT_LOOKS; look++) {
		started = __atomic_load_n(&test_destroyed[(unsigned char)letter], __ATOMIC_SEQ_CST);
		if (started != 0)
			return;
		test_sleep(20);
	}
	test_write("timeout ");
}

/* Opens an object and closes it, TEST_CYCLES times, and writes how it went. */
static void
test_cycle(
	const char *name)
{
	void *handle;
	unsigned round;
	unsigned opened;
	int closed;

	/* Counts the opens that worked; each of them is closed at once. */
	opened = 0;
	for (round = 0; round < TEST_CYCLES; round++) {
		handle = __rtld_dlopen(name, RTLD_NOW);
		if (handle == NULL)
			continue;
		opened++;

		closed = __rtld_dlclose(handle);
		if (closed != 0) {
			test_write("not-closed");
			return;
		}
	}

	/* One word for all of them. */
	if (opened == TEST_CYCLES)
		test_write("cycled");
	else if (opened == 0)
		test_write("none");
	else
		test_write("mixed");
}

/* Writes whether the process maps as many pages as at the last call. */
static void
test_mapped(
	void)
{
	static unsigned long last;
	char text[128];
	unsigned long pages;
	intptr_t fd;
	intptr_t length;
	intptr_t i;

	/* The first number of statm is the size of the address space, in pages. */
	fd = host_call(HOST_SYS_OPEN, (uintptr_t)"/proc/self/statm", 0, 0, 0, 0, 0);
	length = host_call(HOST_SYS_PREAD, (uintptr_t)fd, (uintptr_t)text, sizeof(text), 0, 0, 0);
	(void)host_call(HOST_SYS_CLOSE, (uintptr_t)fd, 0, 0, 0, 0, 0);
	if (length <= 0) {
		test_write("no-statm");
		return;
	}

	/* Reads the number, up to the space after it. */
	pages = 0;
	for (i = 0; i < length && text[i] >= '0' && text[i] <= '9'; i++)
		pages = pages * 10UL + (unsigned long)(text[i] - '0');

	/* Compares it with the last one, and keeps it. */
	if (pages == last)
		test_write("same");
	else
		test_write("changed");
	last = pages;
}

/*
 * Carries out a command that changes which file the name lib1.so names in the
 * directory of the libraries, and writes its word.  Returns 0 when the command
 * is none of these.
 */
static int
test_move_library(
	const char *command)
{
	int failed;

	/* Each command moves fixed names, and can be taken back. */
	if (rtld_strcmp(command, "hide") == 0) {
		failed = test_rename("/lib1.so", "/lib1.so.old");
	} else if (rtld_strcmp(command, "show") == 0) {
		failed = test_rename("/lib1.so.old", "/lib1.so");
	} else if (rtld_strcmp(command, "swap") == 0) {
		failed = test_rename("/lib1.so", "/lib1.so.old");
		failed |= test_rename("/lib1.so.new", "/lib1.so");
	} else if (rtld_strcmp(command, "unswap") == 0) {
		failed = test_rename("/lib1.so", "/lib1.so.new");
		failed |= test_rename("/lib1.so.old", "/lib1.so");
	} else {
		return 0;
	}

	/* Says whether every rename worked. */
	if (failed)
		test_write("failed");
	else
		test_write("done");

	/* The command was one of these. */
	return 1;
}

/*
 * Renames one name of the directory of the libraries to another, each given
 * with its leading slash.  Returns 0, or 1 when that did not work.
 */
static int
test_rename(
	const char *from,
	const char *to)
{
	char from_path[RTLD_PATH_MAX];
	char to_path[RTLD_PATH_MAX];
	size_t length;
	intptr_t answer;

	/* The directory, then the name. */
	copy_path(from_path, test_directory);
	length = rtld_strlen(from_path);
	copy_path(from_path + length, from);
	copy_path(to_path, test_directory);
	copy_path(to_path + length, to);

	answer = host_call(HOST_SYS_RENAME, (uintptr_t)from_path, (uintptr_t)to_path, 0, 0, 0, 0);
	if (answer < 0)
		return 1;

	/* Succeeded: the file is known by the new name. */
	return 0;
}

/* Sleeps for a time, without the host's C library. */
static void
test_sleep(
	unsigned long microseconds)
{
	unsigned long time[2];

	/* Seconds and nanoseconds, as the host's nanosleep() takes them. */
	time[0] = microseconds / 1000000UL;
	time[1] = microseconds % 1000000UL * 1000UL;
	(void)host_call(HOST_SYS_NANOSLEEP, (uintptr_t)time, 0, 0, 0, 0, 0);
}

/* Whether the list of initialized objects holds each once, linked both ways. */
static int
test_list_whole(
	void)
{
	struct rtld_object *object;
	struct rtld_object *previous;
	unsigned count;
	int whole;

	/* Walks it forwards under the lock, checking each link back. */
	loader_lock();

	previous = NULL;
	count = 0;
	whole = 1;
	for (object = initialization_head; object != NULL; object = object->init_next) {
		if (object->init_prev != previous || count > object_count) {
			whole = 0;
			break;
		}
		previous = object;
		count++;
	}
	if (whole && previous != initialization_tail)
		whole = 0;

	loader_unlock();

	/* Reports whether both ends and every link agree. */
	return whole;
}

/*
 * Runs the rounds of the command rN: two threads open libt.so and libu.so,
 * which need libs.so, at once, and the main thread checks each round and
 * closes what they opened.
 */
static void
test_stress(
	const char *count)
{
	unsigned rounds;
	unsigned round;
	unsigned twice;
	unsigned never;
	unsigned broken;
	unsigned ready;
	unsigned done;
	int whole;

	/* The number of rounds, in decimal. */
	rounds = 0;
	for (; *count != '\0'; count++)
		rounds = rounds * 10U + (unsigned)(*count - '0');

	/* The two threads, which wait for each round. */
	test_library_path('t', test_round_paths[0]);
	test_library_path('u', test_round_paths[1]);
	__atomic_store_n(&test_rounds, rounds, __ATOMIC_SEQ_CST);
	test_spawn(1);
	test_spawn(2);

	/* Starts each round once both wait, and checks it once both are back. */
	twice = 0;
	never = 0;
	broken = 0;
	for (round = 1; round <= rounds; round++) {
		for (;;) {
			ready = __atomic_load_n(&test_ready, __ATOMIC_SEQ_CST);
			if (ready == 2)
				break;
			(void)host_call(HOST_SYS_SCHED_YIELD, 0, 0, 0, 0, 0, 0);
		}
		__atomic_store_n(&test_ready, 0U, __ATOMIC_SEQ_CST);
		__atomic_store_n(&test_done, 0U, __ATOMIC_SEQ_CST);

		/* The constructors of the last round's objects are forgotten. */
		test_started['s'] = 0;
		test_started['t'] = 0;
		test_started['u'] = 0;
		test_ended['s'] = 0;
		test_ended['t'] = 0;
		test_ended['u'] = 0;
		__atomic_store_n(&test_turn, round, __ATOMIC_SEQ_CST);

		for (;;) {
			done = __atomic_load_n(&test_done, __ATOMIC_SEQ_CST);
			if (done == 2)
				break;
			(void)host_call(HOST_SYS_SCHED_YIELD, 0, 0, 0, 0, 0, 0);
		}
		/* The constructor of libs.so ran once in the round. */
		if (test_started['s'] > 1)
			twice++;
		else if (test_started['s'] == 0)
			never++;

		/* A broken list ends the rounds. */
		whole = test_list_whole();
		if (!whole) {
			broken++;
			break;
		}

		/* Unloads all three, so that the next round loads them again. */
		(void)__rtld_dlclose(test_round_handles[0]);
		(void)__rtld_dlclose(test_round_handles[1]);
	}
	test_join(1);
	test_join(2);

	/* One line of counts. */
	test_write("rounds=");
	test_write_number((int)rounds);
	test_write(" twice=");
	test_write_number((int)twice);
	test_write(" never=");
	test_write_number((int)never);
	test_write(" early=");
	test_write_number((int)__atomic_load_n(&test_early, __ATOMIC_SEQ_CST));
	test_write(" broken=");
	test_write_number((int)broken);
}

/* One of the two threads of the command rN. */
static void
test_stress_thread(
	unsigned me)
{
	unsigned round;
	unsigned rounds;
	unsigned turn;
	unsigned ended;

	/* Each round: wait for the turn, open, and see that libs.so is ready. */
	rounds = __atomic_load_n(&test_rounds, __ATOMIC_SEQ_CST);
	for (round = 1; round <= rounds; round++) {
		__atomic_fetch_add(&test_ready, 1U, __ATOMIC_SEQ_CST);
		for (;;) {
			turn = __atomic_load_n(&test_turn, __ATOMIC_SEQ_CST);
			if (turn == round)
				break;
			(void)host_call(HOST_SYS_SCHED_YIELD, 0, 0, 0, 0, 0, 0);
		}

		test_round_handles[me] = __rtld_dlopen(test_round_paths[me], RTLD_NOW);
		ended = __atomic_load_n(&test_ended['s'], __ATOMIC_SEQ_CST);
		if (!ended)
			__atomic_fetch_add(&test_early, 1U, __ATOMIC_SEQ_CST);

		__atomic_fetch_add(&test_done, 1U, __ATOMIC_SEQ_CST);
	}
}

/*
 * Carries out the command TN: the threads that throw and the one that opens and
 * closes meanwhile.  A thread that waits for ever keeps the command from
 * ending, which the caller's time limit shows.
 */
static void
test_throw(
	const char *count)
{
	char path[RTLD_PATH_MAX];
	void *handle;
	void *runtime;
	uintptr_t *iterate;
	unsigned *thrown;
	unsigned *caught;
	unsigned throws;
	unsigned least;
	unsigned failures;
	unsigned number;

	/* The number of exceptions, in decimal. */
	throws = 0;
	for (; *count != '\0'; count++)
		throws = throws * 10U + (unsigned)(*count - '0');

	/* The library that catches, and with it the one that throws and the runtime. */
	test_library_path('t', path);
	handle = __rtld_dlopen(path, RTLD_NOW);
	test_library_path('r', path);
	runtime = __rtld_dlopen(path, RTLD_NOW);
	if (handle == NULL || runtime == NULL) {
		test_write("none");
		return;
	}

	/* The unwinder asks the loader under test for the objects. */
	iterate = __rtld_dlsym(runtime, "throw_iterate");
	thrown = __rtld_dlsym(runtime, "throw_thrown");
	caught = __rtld_dlsym(runtime, "throw_caught");
	test_throw_function = (int (*)(int))(uintptr_t)__rtld_dlsym(handle, "throw_through");
	if (iterate == NULL || thrown == NULL || caught == NULL || test_throw_function == NULL) {
		test_write("no-function");
		return;
	}
	*iterate = (uintptr_t)test_look_iterate;

	/* All four threads at once; the numbers say which part each has. */
	__atomic_store_n(&test_throws, throws, __ATOMIC_SEQ_CST);
	for (number = 1; number <= TEST_THREADS; number++)
		test_spawn(number);
	for (number = 1; number <= TEST_THREADS; number++)
		test_join(number);
	__atomic_store_n(&test_throws, 0U, __ATOMIC_SEQ_CST);

	/*
	 * Two threads threw all theirs, and the third one each round, with a
	 * constructor and a destructor at least once.  A library may be opened
	 * again before the thread that unloads it has come to it, and then
	 * neither runs, so how often they did is not known.
	 */
	least = 2U * throws + throws / 8U + 2U;
	failures = __atomic_load_n(&test_throw_failures, __ATOMIC_SEQ_CST);
	if (*thrown >= least && *caught == *thrown && failures == 0) {
		test_write("caught");
		return;
	}

	/* What was missing. */
	test_write("least=");
	test_write_number((int)least);
	test_write(" thrown=");
	test_write_number((int)*thrown);
	test_write(" caught=");
	test_write_number((int)*caught);
	test_write(" failed=");
	test_write_number((int)failures);
}

/* The dl_iterate_phdr() of the unwinder: the loader's, with a look that may sleep. */
static int
test_look_iterate(
	int (*callback)(struct dl_phdr_info *, size_t, void *),
	void *argument)
{
	struct test_look look;
	int answer;

	look.callback = callback;
	look.argument = argument;
	answer = __rtld_dl_iterate_phdr(test_look_visit, &look);

	/* What the unwinder's callback returned last. */
	return answer;
}

/*
 * Hands one object on, sometimes long after the loader named it, and then looks
 * first that it is still there.
 */
static int
test_look_visit(
	struct dl_phdr_info *info,
	size_t size,
	void *argument)
{
	struct test_look *look;
	const unsigned char *header;
	unsigned count;
	int answer;

	/* The ELF header faults, or is another's, when the object went meanwhile. */
	count = __atomic_fetch_add(&test_looks, 1U, __ATOMIC_RELAXED);
	if (count % TEST_LOOKS_A_SLEEP == 0) {
		test_sleep(100);
		header = (const unsigned char *)info->dlpi_addr;
		if (header[0] != 0x7f || header[1] != 'E')
			__atomic_fetch_add(&test_throw_failures, 1U, __ATOMIC_SEQ_CST);
	}

	look = argument;
	answer = look->callback(info, size, look->argument);

	/* Nonzero once the unwinder found the object it looks for. */
	return answer;
}

/* The part of each of the four threads of the command TN. */
static void
test_throw_thread(
	unsigned long number)
{
	unsigned throws;
	unsigned i;
	int value;

	/* The last thread opens and closes until the others are done. */
	if (number == TEST_THREADS) {
		test_reload_until_thrown();
		return;
	}

	/* The third one throws in a library that comes and goes. */
	if (number == TEST_THREADS - 1) {
		test_throw_in_reloaded();
		__atomic_fetch_add(&test_throwers_ended, 1U, __ATOMIC_SEQ_CST);
		return;
	}

	/* The first two throw through the libraries that stay. */
	throws = __atomic_load_n(&test_throws, __ATOMIC_SEQ_CST);
	for (i = 0; i < throws; i++) {
		value = test_throw_function((int)i);
		if (value != (int)i)
			__atomic_fetch_add(&test_throw_failures, 1U, __ATOMIC_SEQ_CST);
	}
	__atomic_fetch_add(&test_throwers_ended, 1U, __ATOMIC_SEQ_CST);
}

/* Opens libv.so, throws in it and closes it, over and over. */
static void
test_throw_in_reloaded(
	void)
{
	char path[RTLD_PATH_MAX];
	void *handle;
	int (*function)(int value);
	unsigned rounds;
	unsigned i;
	int value;
	int closed;

	/* Nothing else uses the library, so each round maps and unmaps it. */
	test_library_path('v', path);
	rounds = __atomic_load_n(&test_throws, __ATOMIC_SEQ_CST) / 8U;
	for (i = 0; i < rounds; i++) {
		handle = __rtld_dlopen(path, RTLD_NOW);
		function = (int (*)(int))(uintptr_t)__rtld_dlsym(handle, "throw_within");
		if (handle == NULL || function == NULL) {
			__atomic_fetch_add(&test_throw_failures, 1U, __ATOMIC_SEQ_CST);
			continue;
		}

		/* The value comes back with the exception. */
		value = function((int)i);
		if (value != (int)i)
			__atomic_fetch_add(&test_throw_failures, 1U, __ATOMIC_SEQ_CST);

		closed = __rtld_dlclose(handle);
		if (closed != 0)
			__atomic_fetch_add(&test_throw_failures, 1U, __ATOMIC_SEQ_CST);
	}
}

/* Opens and closes libs.so until the three threads have thrown all theirs. */
static void
test_reload_until_thrown(
	void)
{
	char path[RTLD_PATH_MAX];
	void *handle;
	unsigned ended;

	/* At least once, however fast the others are. */
	test_library_path('s', path);
	do {
		handle = __rtld_dlopen(path, RTLD_NOW);
		if (handle == NULL || __rtld_dlclose(handle) != 0)
			__atomic_fetch_add(&test_throw_failures, 1U, __ATOMIC_SEQ_CST);
		ended = __atomic_load_n(&test_throwers_ended, __ATOMIC_SEQ_CST);
	} while (ended != TEST_THREADS - 1);
}

/*
 * Makes a thread with the host's clone(), which enters test_thread_entry() with
 * the number on the new stack.
 */
__attribute__((naked)) static long
test_clone(
	unsigned long flags,
	void *stack,
	void *tls,
	unsigned long number)
{
	__asm__("movq %rcx, %r9\n\t"
	    "movq %rdx, %r8\n\t"
	    "xorl %edx, %edx\n\t"
	    "xorl %r10d, %r10d\n\t"
	    "movl $56, %eax\n\t"
	    "syscall\n\t"
	    "testq %rax, %rax\n\t"
	    "jnz 1f\n\t"
	    "xorl %ebp, %ebp\n\t"
	    "movq %r9, %rdi\n\t"
	    "call test_thread_entry\n"
	    "1:\n\t"
	    "ret");
}

/*
 * The start of a thread: carries out its part of the script, or of the command
 * rN or TN, then ends the thread alone.
 */
__attribute__((used)) void
test_thread_entry(
	unsigned long number)
{
	unsigned rounds;
	unsigned throws;
	unsigned releasing;

	/* The rounds take the place of the script while they run. */
	rounds = __atomic_load_n(&test_rounds, __ATOMIC_SEQ_CST);

	/* So do the exceptions, */
	throws = __atomic_load_n(&test_throws, __ATOMIC_SEQ_CST);

	/* and the release of the holds. */
	releasing = __atomic_load_n(&test_releasing, __ATOMIC_SEQ_CST);
	if (releasing) {
		test_release_holds();
	} else if (rounds != 0) {
		test_stress_thread((unsigned)number - 1U);
	} else if (throws != 0) {
		test_throw_thread(number);
	} else {
		test_script_run((char)('0' + number));
	}

	__atomic_store_n(&test_thread_ended[number], 1U, __ATOMIC_SEQ_CST);

	/* Ends this thread; the process goes on. */
	for (;;)
		(void)host_call(HOST_SYS_EXIT, 0, 0, 0, 0, 0, 0);
}
