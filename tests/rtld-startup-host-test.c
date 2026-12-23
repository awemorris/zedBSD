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
 *
 * A constructor of some objects calls hook(), which opens a library by name and
 * closes it; "+" is written when both worked, "?" when one did not.  Given an
 * empty name, hook() writes the foo of the global scope instead, as p does.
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
#define HOST_SYS_ARCH_PRCTL	158
#define HOST_SYS_EXIT_GROUP	231

/* The host's mmap() flags. */
#define HOST_MAP_SHARED		0x01
#define HOST_MAP_PRIVATE	0x02
#define HOST_MAP_FIXED		0x10
#define HOST_MAP_ANONYMOUS	0x20
#define HOST_MAP_NOREPLACE	0x100000

/* The host's requests for the thread pointer. */
#define HOST_ARCH_SET_FS	0x1002
#define HOST_ENOENT		2

/* The words of the host's struct stat that hold the identity and the size. */
#define HOST_STAT_WORDS		40
#define HOST_STAT_DEVICE	0
#define HOST_STAT_INODE		1
#define HOST_STAT_SIZE		6

/* The most objects one run opens. */
#define TEST_HANDLES_MAX	8

/* The room of the program and of the interpreter, larger than either. */
#define TEST_IMAGE_SIZE		(1024U * 1024U)

/* What dlopen() returned, in the order of the commands. */
static void *test_handles[TEST_HANDLES_MAX];

/* How many of test_handles are filled. */
static unsigned test_handle_count;

/* The thread pointer the loader set, zero before it does. */
static uintptr_t test_thread_pointer;

/* Holds the program or the interpreter while its segments are copied. */
static unsigned char test_file[TEST_IMAGE_SIZE];

static intptr_t host_call(long number, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5);
static uintptr_t test_map_file(const char *path);
static void test_hook(const char *name);
static void *test_dlsym(void *value, const char *name);
static void test_command(const char *command);
static int test_open_flags(char command);
static void test_list(void);
static void test_scope(void);
static void test_letter(const struct rtld_object *object);
static void test_get(void *handle);
static void test_foo(void *handle);
static void test_version(void *handle);
static void test_ask(void *handle);
static void test_value(const int *foo);
static void test_write(const char *text);
static void test_write_number(int number);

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
		return host_call(HOST_SYS_MUNMAP, a0, a1, 0, 0, 0, 0);
	case KERN_SYS_mprotect:
		return host_call(HOST_SYS_MPROTECT, a0, a1, a2, 0, 0, 0);
	case KERN_SYS_mmap:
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
	case KERN_SYS_readlinkat:
		/* The names stay as they were given. */
		return -HOST_ENOENT;
	case KERN_SYS_usync:
		/* There is one thread, which never waits. */
		return 0;
	case KERN_SYS_thread_self:
		if (a0 == KERN_THREAD_SELF_GET_TLS)
			return (intptr_t)test_thread_pointer;
		if (a0 == KERN_THREAD_SELF_SET_TLS) {
			test_thread_pointer = a1;
			return host_call(HOST_SYS_ARCH_PRCTL, HOST_ARCH_SET_FS, a1, 0, 0, 0, 0);
		}

		/* The thread's number. */
		return 1;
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
	} else if (command[0] == 'g') {
		test_get(test_handles[number]);
	} else if (command[0] == 'f') {
		test_foo(test_handles[number]);
	} else if (command[0] == 'v') {
		test_version(test_handles[number]);
	} else if (command[0] == 'a') {
		test_ask(test_handles[number]);
	} else if (command[0] == 'c') {
		if (__rtld_dlclose(test_handles[number]) == 0)
			test_write("closed");
		else
			test_write("not-closed");
	} else {
		test_write("bad-command");
	}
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
