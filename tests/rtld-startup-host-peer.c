/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The program tests/rtld-startup-host-test.sh runs under the host's loader, to
 * compare it with rtld-startup-host-test.c.  It takes the same commands, and
 * writes the same word for each.
 */

#define _GNU_SOURCE

#include <dlfcn.h>
#include <link.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most objects one run opens. */
#define PEER_HANDLES_MAX	8

/* What dlopen() returned, in the order of the commands. */
static void *peer_handles[PEER_HANDLES_MAX];

/* How many of peer_handles are filled. */
static unsigned peer_handle_count;

void hook(const char *name);
static void peer_command(const char *command);
static int peer_move_library(const char *command);
static int peer_rename(const char *from, const char *to);
static int peer_open_flags(char command);
static int peer_list(struct dl_phdr_info *info, size_t size, void *directory);
static void peer_get(void *handle);
static void peer_foo(void *handle);
static void peer_version(void *handle);
static void peer_ask(void *handle);
static void peer_value(const int *foo);

/*
 * Carries out the commands, one word each.
 */
int
main(
	int argc,
	char **argv)
{
	int i;

	for (i = 1; i < argc; i++) {
		if (i > 1)
			printf(" ");
		peer_command(argv[i]);
	}
	printf("\n");

	/* Succeeded: every command wrote its word. */
	return 0;
}

/*
 * Opens a library and closes it again, or with an empty name writes the foo of
 * the global scope; a constructor of a library calls this.
 */
void
hook(
	const char *name)
{
	void *handle;
	int closed;

	/* A destructor lists the objects, as an unwinder does for an exception thrown in it. */
	if (name[0] == ':') {
		(void)dl_iterate_phdr(peer_list, NULL);
		return;
	}

	/* The global scope as the constructor sees it. */
	if (name[0] == '\0') {
		peer_foo(dlopen(NULL, RTLD_NOW));
		return;
	}

	/* Opens the library the constructor names. */
	handle = dlopen(name, RTLD_NOW);
	if (handle == NULL) {
		printf("?");
		return;
	}

	/* Closes it, which must not take the running object away. */
	closed = dlclose(handle);
	if (closed != 0) {
		printf("?");
		return;
	}
	printf("+");
}

/* Carries out one command and writes its word. */
static void
peer_command(
	const char *command)
{
	unsigned number;
	int flags;
	int closed;
	const char *message;

	/*
	 * The commands without an argument.  At the start of the program the order
	 * of the host's objects is that of its global scope.
	 */
	if (strcmp(command, "list") == 0 || strcmp(command, "scope") == 0) {
		(void)dl_iterate_phdr(peer_list, NULL);
		return;
	}
	if (strcmp(command, "get") == 0) {
		peer_get(RTLD_DEFAULT);
		return;
	}
	if (strcmp(command, "d") == 0) {
		peer_foo(RTLD_DEFAULT);
		return;
	}
	if (strcmp(command, "p") == 0) {
		peer_foo(dlopen(NULL, RTLD_NOW));
		return;
	}

	/* Changes which file a library's name names. */
	if (peer_move_library(command))
		return;

	/* What dlerror() reports, or "-" when nothing failed. */
	if (strcmp(command, "e") == 0) {
		message = dlerror();
		printf("%s", message == NULL ? "-" : message);
		return;
	}

	/* Opens an object. */
	flags = peer_open_flags(command[0]);
	if (flags != 0 && peer_handle_count < PEER_HANDLES_MAX) {
		peer_handles[peer_handle_count] = dlopen(command + 1, flags);
		printf("%s", peer_handles[peer_handle_count] == NULL ? "none" : "open");
		peer_handle_count++;
		return;
	}

	/* The commands on an object that was opened. */
	number = (unsigned)(command[1] - '0');
	if (number >= peer_handle_count) {
		printf("bad-command");
	} else if (command[0] == 'g') {
		peer_get(peer_handles[number]);
	} else if (command[0] == 'f') {
		peer_foo(peer_handles[number]);
	} else if (command[0] == 'v') {
		peer_version(peer_handles[number]);
	} else if (command[0] == 'a') {
		peer_ask(peer_handles[number]);
	} else if (command[0] == 'q') {
		/* Whether another dlopen() gave the same handle. */
		printf("%s", peer_handles[number] == peer_handles[(unsigned)(command[2] - '0')] ? "same" : "other");
	} else if (command[0] == 'c') {
		closed = dlclose(peer_handles[number]);
		printf("%s", closed == 0 ? "closed" : "not-closed");
	} else {
		printf("bad-command");
	}
}

/*
 * Carries out hide, show, swap or unswap on the names of lib1.so in the
 * directory of the libraries, and writes its word.  Returns 0 when the command
 * is none of these.
 */
static int
peer_move_library(
	const char *command)
{
	int failed;

	/* Each command moves fixed names, and can be taken back. */
	if (strcmp(command, "hide") == 0) {
		failed = peer_rename("/lib1.so", "/lib1.so.old");
	} else if (strcmp(command, "show") == 0) {
		failed = peer_rename("/lib1.so.old", "/lib1.so");
	} else if (strcmp(command, "swap") == 0) {
		failed = peer_rename("/lib1.so", "/lib1.so.old");
		failed |= peer_rename("/lib1.so.new", "/lib1.so");
	} else if (strcmp(command, "unswap") == 0) {
		failed = peer_rename("/lib1.so", "/lib1.so.new");
		failed |= peer_rename("/lib1.so.old", "/lib1.so");
	} else {
		return 0;
	}

	/* Says whether every rename worked. */
	printf("%s", failed ? "failed" : "done");

	/* The command was one of these. */
	return 1;
}

/*
 * Renames one name of the directory of LD_LIBRARY_PATH to another, each given
 * with its leading slash.  Returns 0, or 1 when that did not work.
 */
static int
peer_rename(
	const char *from,
	const char *to)
{
	const char *directory;
	char from_path[4096];
	char to_path[4096];
	int length;
	int result;

	/* The libraries lie in the directory the loader searches. */
	directory = getenv("LD_LIBRARY_PATH");
	if (directory == NULL)
		return 1;

	/* The two paths, neither cut short. */
	length = snprintf(from_path, sizeof(from_path), "%s%s", directory, from);
	if (length < 0 || (size_t)length >= sizeof(from_path))
		return 1;
	length = snprintf(to_path, sizeof(to_path), "%s%s", directory, to);
	if (length < 0 || (size_t)length >= sizeof(to_path))
		return 1;

	result = rename(from_path, to_path);
	if (result != 0)
		return 1;

	/* Succeeded: the file is known by the new name. */
	return 0;
}

/* Gives the flags of dlopen() that a command asks for, or 0 when it opens nothing. */
static int
peer_open_flags(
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

/* Writes the letter of one object, when it is one of the test's. */
static int
peer_list(
	struct dl_phdr_info *info,
	size_t size,
	void *directory)
{
	const char *name;

	(void)size;
	(void)directory;

	/* The test's libraries lie in a directory named "objects". */
	name = strstr(info->dlpi_name, "/objects/lib");
	if (name != NULL)
		printf("%c", name[strlen("/objects/lib")]);

	/* Goes on to the next object. */
	return 0;
}

/* Calls the get() a lookup finds and writes what it returns. */
static void
peer_get(
	void *handle)
{
	int (*get)(void);

	*(void **)&get = dlsym(handle, "get");
	if (get == NULL)
		printf("none");
	else
		printf("%d", get());
}

/* Writes the value of the foo a lookup finds. */
static void
peer_foo(
	void *handle)
{
	const int *foo;

	foo = dlsym(handle, "foo");
	peer_value(foo);
}

/* Writes the value of the foo of version V1 that dlvsym() finds. */
static void
peer_version(
	void *handle)
{
	const int *foo;

	foo = dlvsym(handle, "foo", "V1");
	peer_value(foo);
}

/* Calls the ask() a handle finds and writes the value of the foo it got. */
static void
peer_ask(
	void *handle)
{
	const int *(*ask)(void *);
	const int *foo;

	*(void **)&ask = dlsym(handle, "ask");
	if (ask == NULL) {
		printf("no-ask");
		return;
	}

	foo = ask(RTLD_DEFAULT);
	peer_value(foo);
}

/* Writes what a foo holds, or "none" when there is none. */
static void
peer_value(
	const int *foo)
{
	if (foo == NULL)
		printf("none");
	else
		printf("%d", *foo);
}
