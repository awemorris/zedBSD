/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Takes the headers the tree no longer has out of the build's sysroot.
 *
 *   sysroot-headers --build BUILD --include DIRECTORY --list LIST HEADER...
 *
 * The headers are the ones the sysroot should have, relative to DIRECTORY,
 * which is the sysroot's usr/include.  LIST keeps them from one build to the
 * next: when it already says the same nothing is done, and otherwise every
 * other file of DIRECTORY is removed, then every directory that leads to no
 * header of the list, and LIST is written.
 *
 * Nothing is removed unless DIRECTORY is, with every symbolic link resolved,
 * sysroot/usr/include in BUILD.  The removal itself does not use that path
 * again: it opens BUILD, goes down one directory at a time without following
 * a symbolic link, and removes a name only in a directory it holds open, so
 * that a link put in the place of a directory meanwhile leads it nowhere
 * else.  An empty or an unexpected value, a directory that cannot be read and
 * a file that cannot be removed are errors: the exit status is 1 and LIST
 * stays as it was, so that the next build tries again.  A command line that
 * cannot be read is an error with the exit status 2.
 *
 * The program is built for the machine that runs the build and uses only
 * POSIX.  It ends with its first error, so the memory and the descriptors it
 * holds are given back by the system.
 */

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* A directory itself, never what a symbolic link of its name leads to. */
#define OPEN_DIRECTORY (O_RDONLY | O_DIRECTORY | O_NOFOLLOW)

/* The exit status of a refusal and of a failure. */
#define EXIT_REFUSED 1

/* The exit status of a command line that cannot be read. */
#define EXIT_USAGE 2

/* How many symbolic links of one path are followed. */
#define LINKS_MAX 40

/* The line that says how the program is called. */
#define USAGE "usage: sysroot-headers --build BUILD --include DIRECTORY --list LIST HEADER...\n"

/*
 * A growing set of strings the program owns: the headers, the directories
 * that lead to them, or the names found in one directory.  It is searched
 * only after it has been sorted.
 */
struct names {
	char **items;
	size_t count;
	size_t capacity;
};

/*
 * What the command line asks for.  The values point into the arguments of
 * the program; headers is an array of its own.
 */
struct options {
	const char *build;
	const char *include;
	const char *list;
	char **headers;
	int header_count;
	int help;
};

/*
 * Where the headers are in the build directory, one directory at a time.
 * It is never changed.
 */
static const char *const include_components[] = { "sysroot", "usr", "include" };

static void parse_options(int argc, char **argv, struct options *options);
static int option_value(const char *name, int argc, char **argv, int *index, const char **value);
static void usage_error(const char *message, const char *detail);
static void fail_system(const char *path);
static void *allocate(size_t size);
static char *copy_string(const char *text);
static char *join(const char *directory, const char *name);
static char *quoted(const char *text);
static int is_blank(const char *text);
static char *current_directory(void);
static char *read_link(const char *path);
static char *resolve_path(const char *path, int follow_links);
static void names_add(struct names *names, char *name);
static void names_sort(struct names *names);
static int names_contains(const struct names *names, const char *name);
static void names_release(struct names *names);
static int compare_names(const void *first, const void *second);
static char *checked_build(const char *build, const char *include);
static void checked_headers(char **headers, int header_count, struct names *checked);
static int header_is_below(const char *header);
static char *list_text(const struct names *headers);
static int list_matches(const char *list, const char *text);
static void leading_directories(const struct names *headers, struct names *directories);
static int open_include(const char *top);
static void read_names(int directory, const char *path, struct names *names);
static void remove_others(int directory, const char *path, const struct names *headers, const struct names *kept);
static void make_parents(const char *list);
static void write_list(const char *list, const char *text);

/*
 * Removes from the sysroot the headers the command line does not name.
 */
int
main(
	int argc,
	char **argv)
{
	struct options options;
	struct names headers;
	struct names kept;
	char *top;
	char *text;
	int matches;
	int directory;

	/* Reads the command line. */
	parse_options(argc, argv, &options);

	/* Only says how to call the program. */
	if (options.help) {
		fputs(USAGE, stdout);
		return 0;
	}

	/* Refuses any directory but the build's own sysroot. */
	top = checked_build(options.build, options.include);

	/* Takes the headers as a set. */
	checked_headers(options.headers, options.header_count, &headers);

	/* Does nothing when the list already says the same. */
	text = list_text(&headers);
	matches = list_matches(options.list, text);
	if (matches)
		return 0;

	/* Removes the rest, unless the build has no sysroot yet. */
	directory = open_include(top);
	if (directory >= 0) {
		leading_directories(&headers, &kept);
		remove_others(directory, "", &headers, &kept);
		close(directory);
		names_release(&kept);
	}

	/* Keeps the headers for the next build, only after all is removed. */
	write_list(options.list, text);

	/* Gives the memory back. */
	free(text);
	free(top);
	free(options.headers);
	names_release(&headers);

	/* Succeeded: the sysroot has no header the list does not name. */
	return 0;
}

/* Reads the options and the headers of the command line, or ends the run. */
static void
parse_options(
	int argc,
	char **argv,
	struct options *options)
{
	const char *argument;
	char missing[64];
	int separator;
	int short_help;
	int long_help;
	int options_ended;
	int taken;
	int index;

	/* Starts with nothing given. */
	memset(options, 0, sizeof(*options));
	options->headers = allocate((size_t)argc * sizeof(*options->headers));
	options_ended = 0;

	/* Sorts each argument into an option or a header. */
	for (index = 1; index < argc; index++) {
		argument = argv[index];

		/* A lone "--" makes every later argument a header. */
		separator = strcmp(argument, "--");
		if (!options_ended && separator == 0) {
			options_ended = 1;
			continue;
		}

		/* Anything that does not look like an option is a header. */
		if (options_ended || argument[0] != '-' || argument[1] == '\0') {
			options->headers[options->header_count] = argv[index];
			options->header_count++;
			continue;
		}

		/* Asks for the usage line. */
		short_help = strcmp(argument, "-h");
		long_help = strcmp(argument, "--help");
		if (short_help == 0 || long_help == 0) {
			options->help = 1;
			return;
		}

		/* The build directory. */
		taken = option_value("--build", argc, argv, &index, &options->build);
		if (taken)
			continue;

		/* The sysroot's directory of headers. */
		taken = option_value("--include", argc, argv, &index, &options->include);
		if (taken)
			continue;

		/* The file that keeps the headers. */
		taken = option_value("--list", argc, argv, &index, &options->list);
		if (taken)
			continue;

		/* Refuses any other option. */
		usage_error("unrecognized arguments: ", argument);
	}

	/* Names every required option that is not given. */
	missing[0] = '\0';
	if (options->build == NULL)
		strcat(missing, ", --build");
	if (options->include == NULL)
		strcat(missing, ", --include");
	if (options->list == NULL)
		strcat(missing, ", --list");

	/* Refuses an incomplete command line, without the leading comma. */
	if (missing[0] != '\0')
		usage_error("the following arguments are required: ", missing + 2);
}

/* Takes the value of one option, written "--name VALUE" or "--name=VALUE"; 0 when the argument is another one. */
static int
option_value(
	const char *name,
	int argc,
	char **argv,
	int *index,
	const char **value)
{
	const char *argument;
	const char *next;
	char complaint[64];
	size_t length;
	int differs;

	/* Compares the argument with the name. */
	argument = argv[*index];
	length = strlen(name);
	differs = strncmp(argument, name, length);
	if (differs != 0)
		return 0;

	/* The value is in the same argument. */
	if (argument[length] == '=') {
		*value = argument + length + 1;
		return 1;
	}

	/* A longer name is another option. */
	if (argument[length] != '\0')
		return 0;

	/* The value is the next argument, which is not an option itself. */
	snprintf(complaint, sizeof(complaint), "%s: expected one argument", name);
	if (*index + 1 >= argc)
		usage_error("argument ", complaint);
	next = argv[*index + 1];
	if (next[0] == '-' && next[1] != '\0')
		usage_error("argument ", complaint);

	*index += 1;
	*value = next;

	/* Succeeded: the value and its argument are taken. */
	return 1;
}

/* Says what is wrong with the command line and ends the run. */
static void
usage_error(
	const char *message,
	const char *detail)
{
	/* Prints the usage line before what is wrong. */
	fputs(USAGE, stderr);
	fprintf(stderr, "sysroot-headers: error: %s%s\n", message, detail);
	exit(EXIT_USAGE);
}

/* Reports the failed operation on a path, as errno says it, and ends the run. */
static void
fail_system(
	const char *path)
{
	char *name;
	int error;

	/* Keeps the error over the allocation below. */
	error = errno;
	name = quoted(path);

	/* Prints the line and ends the run. */
	fprintf(stderr, "sysroot-headers: [Errno %d] %s: %s\n", error, strerror(error), name);
	exit(EXIT_REFUSED);
}

/* Allocates memory, or ends the run. */
static void *
allocate(
	size_t size)
{
	void *memory;

	/* Allocates at least one byte, so that NULL always means a failure. */
	memory = malloc(size == 0 ? 1 : size);
	if (memory == NULL) {
		fputs("sysroot-headers: out of memory\n", stderr);
		exit(EXIT_REFUSED);
	}

	/* Succeeded. */
	return memory;
}

/* Copies a string into memory of its own. */
static char *
copy_string(
	const char *text)
{
	char *copy;
	size_t size;

	/* Copies the characters and the end. */
	size = strlen(text) + 1;
	copy = allocate(size);
	memcpy(copy, text, size);

	/* Succeeded. */
	return copy;
}

/* The path of a name in a directory; the directory "" is the one the path starts in. */
static char *
join(
	const char *directory,
	const char *name)
{
	const char *separator;
	char *path;
	size_t length;
	size_t size;

	/* Puts a separator only between two parts that have none. */
	length = strlen(directory);
	separator = "/";
	if (length == 0)
		separator = "";
	else if (directory[length - 1] == '/')
		separator = "";

	/* Writes the three parts after each other. */
	size = length + strlen(separator) + strlen(name) + 1;
	path = allocate(size);
	snprintf(path, size, "%s%s%s", directory, separator, name);

	/* Succeeded. */
	return path;
}

/* A string between quotes with its special characters escaped, as messages show a value. */
static char *
quoted(
	const char *text)
{
	const char *single;
	const char *twofold;
	char *result;
	char *output;
	unsigned char byte;
	char quote;
	size_t index;

	/* Takes double quotes only for a text with single quotes and no double one. */
	quote = '\'';
	single = strchr(text, '\'');
	twofold = strchr(text, '"');
	if (single != NULL && twofold == NULL)
		quote = '"';

	/* Allocates room for every byte escaped and the two quotes. */
	result = allocate(strlen(text) * 4 + 3);
	output = result;
	*output++ = quote;

	/* Writes each byte, escaped where it would not be read back. */
	for (index = 0; text[index] != '\0'; index++) {
		byte = (unsigned char)text[index];
		if (byte == '\\' || byte == (unsigned char)quote) {
			*output++ = '\\';
			*output++ = (char)byte;
		} else if (byte == '\n') {
			*output++ = '\\';
			*output++ = 'n';
		} else if (byte == '\r') {
			*output++ = '\\';
			*output++ = 'r';
		} else if (byte == '\t') {
			*output++ = '\\';
			*output++ = 't';
		} else if (byte < 0x20 || byte == 0x7f) {
			snprintf(output, 5, "\\x%02x", (unsigned int)byte);
			output += 4;
		} else {
			*output++ = (char)byte;
		}
	}

	/* Closes the quotes. */
	*output++ = quote;
	*output = '\0';

	/* Succeeded. */
	return result;
}

/* Tells whether a value is empty or has only white space. */
static int
is_blank(
	const char *text)
{
	unsigned char byte;
	size_t index;
	int space;

	/* Looks for a character that is not white space; 0x1c to 0x1f count as white space too. */
	for (index = 0; text[index] != '\0'; index++) {
		byte = (unsigned char)text[index];
		space = isspace(byte);
		if (!space && (byte < 0x1c || byte > 0x1f))
			return 0;
	}

	/* Succeeded: there is none. */
	return 1;
}

/* The path of the current directory, in memory of its own. */
static char *
current_directory(void)
{
	char *buffer;
	char *found;
	size_t size;

	/* Grows the buffer until the path fits. */
	for (size = 256;; size *= 2) {
		buffer = allocate(size);
		found = getcwd(buffer, size);
		if (found != NULL)
			break;
		if (errno != ERANGE)
			fail_system(".");
		free(buffer);
	}

	/* Succeeded. */
	return buffer;
}

/* The target of a symbolic link, or NULL when it cannot be read. */
static char *
read_link(
	const char *path)
{
	char *buffer;
	ssize_t length;
	size_t size;

	/* Grows the buffer until the target leaves room for its end. */
	for (size = 256;; size *= 2) {
		buffer = allocate(size);
		length = readlink(path, buffer, size);
		if (length < 0) {
			free(buffer);
			return NULL;
		}

		/* A target that fills the buffer may have been cut off. */
		if ((size_t)length < size)
			break;
		free(buffer);
	}

	/* Ends the target, which readlink does not do. */
	buffer[length] = '\0';

	/* Succeeded. */
	return buffer;
}

/*
 * The absolute path of a path, without ".", ".." and doubled separators.
 * With follow_links every symbolic link on the way is resolved; a part that
 * does not exist stays as it is written, so that the path of a directory not
 * made yet can be compared too.
 */
static char *
resolve_path(
	const char *path,
	int follow_links)
{
	struct stat status;
	char *resolved;
	char *remaining;
	char *longer;
	char *next;
	char *name;
	char *slash;
	char *candidate;
	char *target;
	int links;
	int found;
	int here;
	int above;

	/* Starts at the root, or at the current directory for a relative path. */
	if (path[0] == '/')
		resolved = copy_string("/");
	else
		resolved = current_directory();
	remaining = copy_string(path);
	next = remaining;
	links = 0;

	/* Takes one part of the path after the other. */
	while (*next != '\0') {
		name = next;
		slash = strchr(name, '/');
		if (slash == NULL) {
			next = name + strlen(name);
		} else {
			*slash = '\0';
			next = slash + 1;
		}

		/* An empty part and "." stay where they are. */
		here = strcmp(name, ".");
		if (name[0] == '\0' || here == 0)
			continue;

		/* ".." goes up, and stays at the root there. */
		above = strcmp(name, "..");
		if (above == 0) {
			slash = strrchr(resolved, '/');
			if (slash == resolved)
				resolved[1] = '\0';
			else
				*slash = '\0';
			continue;
		}

		/* A symbolic link puts its target in front of the rest. */
		candidate = join(resolved, name);
		target = NULL;
		if (follow_links && links < LINKS_MAX) {
			found = lstat(candidate, &status);
			if (found == 0 && S_ISLNK(status.st_mode))
				target = read_link(candidate);
		}

		/* Goes through the target of the link from where the link is. */
		if (target != NULL) {
			links++;
			longer = join(target, next);
			free(remaining);
			remaining = longer;
			next = remaining;
			if (target[0] == '/') {
				free(resolved);
				resolved = copy_string("/");
			}
			free(target);
			free(candidate);
			continue;
		}

		free(resolved);
		resolved = candidate;
	}

	free(remaining);

	/* Succeeded. */
	return resolved;
}

/* Adds a string to a set, which owns it from now on. */
static void
names_add(
	struct names *names,
	char *name)
{
	char **items;
	size_t capacity;

	/* Makes room when the array is full. */
	if (names->count == names->capacity) {
		capacity = names->capacity * 2 + 16;
		items = allocate(capacity * sizeof(*items));
		if (names->count != 0)
			memcpy(items, names->items, names->count * sizeof(*items));
		free(names->items);
		names->items = items;
		names->capacity = capacity;
	}

	/* Puts the string at the end. */
	names->items[names->count] = name;
	names->count++;
}

/* Sorts a set by the bytes of its strings and takes out what is there twice. */
static void
names_sort(
	struct names *names)
{
	size_t index;
	size_t count;
	int differs;

	/* An empty set is sorted. */
	if (names->count == 0)
		return;

	qsort(names->items, names->count, sizeof(*names->items), compare_names);

	/* Keeps the first of each run of equal strings. */
	count = 1;
	for (index = 1; index < names->count; index++) {
		differs = strcmp(names->items[index], names->items[count - 1]);
		if (differs == 0) {
			free(names->items[index]);
		} else {
			names->items[count] = names->items[index];
			count++;
		}
	}

	names->count = count;
}

/* Tells whether a sorted set has a string. */
static int
names_contains(
	const struct names *names,
	const char *name)
{
	void *found;

	/* An empty set has none. */
	if (names->count == 0)
		return 0;

	/* Searches the sorted array. */
	found = bsearch(&name, names->items, names->count, sizeof(*names->items), compare_names);
	if (found == NULL)
		return 0;

	/* Succeeded: the string is there. */
	return 1;
}

/* Frees a set and its strings. */
static void
names_release(
	struct names *names)
{
	size_t index;

	/* Frees each string before the array. */
	for (index = 0; index < names->count; index++)
		free(names->items[index]);
	free(names->items);
	memset(names, 0, sizeof(*names));
}

/* Orders two strings of a set for qsort and bsearch. */
static int
compare_names(
	const void *first,
	const void *second)
{
	const char *const *left;
	const char *const *right;
	int order;

	/* Compares the strings the two entries point to. */
	left = first;
	right = second;
	order = strcmp(*left, *right);

	/* Succeeded: the order of the two strings. */
	return order;
}

/* The resolved path of the build directory, or the end of the run when include is not its sysroot's usr/include. */
static char *
checked_build(
	const char *build,
	const char *include)
{
	char *top;
	char *expected;
	char *directory;
	int build_blank;
	int include_blank;
	int differs;
	int root;

	/* Refuses an empty value, which would resolve to the current directory. */
	build_blank = is_blank(build);
	include_blank = is_blank(include);
	if (build_blank || include_blank) {
		fprintf(stderr, "sysroot-headers: the build directory (%s) or the directory of the headers (%s) is empty\n", quoted(build), quoted(include));
		exit(EXIT_REFUSED);
	}

	/* Refuses the root of the file system as a build directory. */
	top = resolve_path(build, 1);
	root = strcmp(top, "/");
	if (root == 0) {
		fprintf(stderr, "sysroot-headers: the build directory (%s) is the root of the file system\n", quoted(build));
		exit(EXIT_REFUSED);
	}

	/* Refuses a directory of headers that is not the build's own. */
	expected = join(top, "sysroot/usr/include");
	directory = resolve_path(include, 1);
	differs = strcmp(directory, expected);
	if (differs != 0) {
		fprintf(stderr, "sysroot-headers: the directory of the headers is %s, not %s; nothing is removed\n", directory, expected);
		exit(EXIT_REFUSED);
	}

	free(expected);
	free(directory);

	/* Succeeded. */
	return top;
}

/* Collects the headers as a sorted set, or ends the run when there is none or one leads out of the directory. */
static void
checked_headers(
	char **headers,
	int header_count,
	struct names *checked)
{
	int below;
	int index;

	/* Refuses to take every header away. */
	if (header_count == 0) {
		fputs("sysroot-headers: no header is given; nothing is removed\n", stderr);
		exit(EXIT_REFUSED);
	}

	/* Takes each header that stays below the directory. */
	memset(checked, 0, sizeof(*checked));
	for (index = 0; index < header_count; index++) {
		below = header_is_below(headers[index]);
		if (!below) {
			fprintf(stderr, "sysroot-headers: %s is not a path below the directory of the headers; nothing is removed\n", quoted(headers[index]));
			exit(EXIT_REFUSED);
		}

		names_add(checked, copy_string(headers[index]));
	}

	/* Sorts the set for the searches and for the text of the list. */
	names_sort(checked);
}

/* Tells whether a header is a plain relative path: no part of it is empty, "." or "..". */
static int
header_is_below(
	const char *header)
{
	const char *part;
	size_t length;

	/* Checks one part between separators after the other. */
	part = header;
	for (;;) {
		length = strcspn(part, "/");

		/* An empty part is a leading, trailing or doubled separator. */
		if (length == 0)
			return 0;

		/* "." and ".." name another directory. */
		if (length == 1 && part[0] == '.')
			return 0;
		if (length == 2 && part[0] == '.' && part[1] == '.')
			return 0;

		if (part[length] == '\0')
			break;
		part += length + 1;
	}

	/* Succeeded: the header is below the directory. */
	return 1;
}

/* The text of the list: each header on a line of its own. */
static char *
list_text(
	const struct names *headers)
{
	char *text;
	size_t size;
	size_t length;
	size_t position;
	size_t index;

	/* Adds up the lengths of the lines and the end. */
	size = 1;
	for (index = 0; index < headers->count; index++)
		size += strlen(headers->items[index]) + 1;

	/* Writes the lines after each other. */
	text = allocate(size);
	position = 0;
	for (index = 0; index < headers->count; index++) {
		length = strlen(headers->items[index]);
		memcpy(text + position, headers->items[index], length);
		position += length;
		text[position] = '\n';
		position++;
	}

	text[position] = '\0';

	/* Succeeded. */
	return text;
}

/* Tells whether the list file already has exactly the text; a missing file does not. */
static int
list_matches(
	const char *list,
	const char *text)
{
	FILE *stream;
	char buffer[4096];
	size_t length;
	size_t position;
	size_t count;
	int same;
	int differs;
	int failed;

	/* Opens the list of the last build, when there is one. */
	stream = fopen(list, "r");
	if (stream == NULL) {
		if (errno == ENOENT)
			return 0;
		fail_system(list);
	}

	/* Compares the file with the text piece by piece. */
	length = strlen(text);
	position = 0;
	same = 1;
	for (;;) {
		count = fread(buffer, 1, sizeof(buffer), stream);
		if (count == 0)
			break;

		/* A longer file or another piece is another list. */
		if (count > length - position) {
			same = 0;
			break;
		}
		differs = memcmp(text + position, buffer, count);
		if (differs != 0) {
			same = 0;
			break;
		}

		position += count;
	}

	/* A list that cannot be read is an error, not another list. */
	failed = ferror(stream);
	if (failed)
		fail_system(list);
	fclose(stream);

	/* A shorter file is another list too. */
	if (position != length)
		same = 0;

	/* Succeeded: tells whether the two are equal. */
	return same;
}

/* Collects the directories that lead to a header, relative to the directory of the headers. */
static void
leading_directories(
	const struct names *headers,
	struct names *directories)
{
	char *parent;
	char *slash;
	size_t index;

	/* Takes every parent of every header. */
	memset(directories, 0, sizeof(*directories));
	for (index = 0; index < headers->count; index++) {
		parent = copy_string(headers->items[index]);
		for (;;) {
			slash = strrchr(parent, '/');
			if (slash == NULL)
				break;
			*slash = '\0';
			names_add(directories, copy_string(parent));
		}

		free(parent);
	}

	/* Sorts the set for the searches. */
	names_sort(directories);
}

/* The directory of the headers held open, or -1 when the build has no sysroot yet. */
static int
open_include(
	const char *top)
{
	int directory;
	int below;
	int error;
	size_t index;

	/* Opens the build directory itself. */
	directory = open(top, OPEN_DIRECTORY);
	if (directory < 0) {
		if (errno == ENOENT)
			return -1;
		fail_system(top);
	}

	/* Goes down one directory at a time without following a link. */
	for (index = 0; index < sizeof(include_components) / sizeof(include_components[0]); index++) {
		below = openat(directory, include_components[index], OPEN_DIRECTORY);
		error = errno;
		close(directory);
		if (below < 0) {
			if (error == ENOENT)
				return -1;
			errno = error;
			fail_system(include_components[index]);
		}

		directory = below;
	}

	/* Succeeded: the directory of the headers is open. */
	return directory;
}

/* Collects the sorted names of an open directory, without "." and "..". */
static void
read_names(
	int directory,
	const char *path,
	struct names *names)
{
	struct dirent *entry;
	DIR *stream;
	int copy;
	int here;
	int above;

	/* Reads through a descriptor of its own, which closedir closes. */
	copy = dup(directory);
	if (copy < 0)
		fail_system(path);
	stream = fdopendir(copy);
	if (stream == NULL)
		fail_system(path);

	/* Takes every name. */
	memset(names, 0, sizeof(*names));
	for (;;) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL)
			break;
		here = strcmp(entry->d_name, ".");
		above = strcmp(entry->d_name, "..");
		if (here == 0 || above == 0)
			continue;
		names_add(names, copy_string(entry->d_name));
	}

	/* A directory another make removed meanwhile reads as empty. */
	if (errno != 0 && errno != ENOENT)
		fail_system(path);
	closedir(stream);

	/* Sorts the names, so that every run takes them in the same order. */
	names_sort(names);
}

/* Removes from an open directory what is no header and leads to none; path is its own, "" for the first one. */
static void
remove_others(
	int directory,
	const char *path,
	const struct names *headers,
	const struct names *kept)
{
	struct names names;
	struct stat status;
	const char *name;
	char *relative;
	size_t index;
	int below;
	int result;
	int listed;

	/* Takes the names first, so that removing them does not disturb the reading. */
	read_names(directory, path[0] == '\0' ? "." : path, &names);

	/*
	 * Takes each name.  A name that is gone meanwhile (ENOENT) was taken
	 * away by another make that takes the same headers away.
	 */
	for (index = 0; index < names.count; index++) {
		name = names.items[index];
		relative = join(path, name);

		/* Looks at the name itself, never at what a link leads to. */
		result = fstatat(directory, name, &status, AT_SYMLINK_NOFOLLOW);
		if (result != 0) {
			if (errno != ENOENT)
				fail_system(name);
			free(relative);
			continue;
		}

		/* A symbolic link is a file here, and only the link goes. */
		if (!S_ISDIR(status.st_mode)) {
			listed = names_contains(headers, relative);
			if (!listed) {
				result = unlinkat(directory, name, 0);
				if (result != 0 && errno != ENOENT)
					fail_system(name);
			}

			free(relative);
			continue;
		}

		/* Removes what is in a directory first. */
		below = openat(directory, name, OPEN_DIRECTORY);
		if (below < 0) {
			if (errno != ENOENT)
				fail_system(name);
			free(relative);
			continue;
		}

		remove_others(below, relative, headers, kept);
		close(below);

		/*
		 * A directory that leads to a header stays, also when it is
		 * empty: another make may just have made it to put the header
		 * in.
		 */
		listed = names_contains(kept, relative);
		if (!listed) {
			result = unlinkat(directory, name, AT_REMOVEDIR);
			if (result != 0 && errno != ENOENT)
				fail_system(name);
		}

		free(relative);
	}

	names_release(&names);
}

/* Makes the directory of the list and the ones above it where they are missing. */
static void
make_parents(
	const char *list)
{
	struct stat status;
	char *path;
	char *slash;
	char *end;
	int result;
	int found;
	int error;

	/* Cuts the last part off the absolute path of the list. */
	path = resolve_path(list, 0);
	slash = strrchr(path, '/');
	if (slash == path)
		slash++;
	*slash = '\0';

	/* Makes each directory from the top down. */
	end = path + 1;
	while (*end != '\0') {
		end = strchr(end, '/');
		if (end != NULL)
			*end = '\0';

		/* A directory that is there, also one just made by another make, is fine. */
		result = mkdir(path, 0777);
		if (result != 0) {
			error = errno;
			found = stat(path, &status);
			if (found != 0 || !S_ISDIR(status.st_mode)) {
				errno = error;
				fail_system(path);
			}
		}

		if (end == NULL)
			break;
		*end = '/';
		end++;
	}

	free(path);
}

/* Replaces the list with the text in one step. */
static void
write_list(
	const char *list,
	const char *text)
{
	FILE *stream;
	char *temporary;
	char *old_name;
	char *new_name;
	size_t size;
	size_t length;
	size_t written;
	int result;
	int error;

	/* Makes the directory the list is in. */
	make_parents(list);

	/*
	 * The kernel's make and the packages' make run at the same time and both
	 * come here, so each writes a file of its own and moves it into place.
	 */
	size = strlen(list) + 32;
	temporary = allocate(size);
	snprintf(temporary, size, "%s.tmp.%ld", list, (long)getpid());

	/* Writes the whole text into the file of its own. */
	stream = fopen(temporary, "w");
	if (stream == NULL)
		fail_system(temporary);
	length = strlen(text);
	written = fwrite(text, 1, length, stream);
	if (written != length)
		fail_system(temporary);
	result = fclose(stream);
	if (result != 0)
		fail_system(temporary);

	/* Moves it over the list. */
	result = rename(temporary, list);
	if (result != 0) {
		error = errno;
		old_name = quoted(temporary);
		new_name = quoted(list);
		fprintf(stderr, "sysroot-headers: [Errno %d] %s: %s -> %s\n", error, strerror(error), old_name, new_name);
		exit(EXIT_REFUSED);
	}

	free(temporary);
}
