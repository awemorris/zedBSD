/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shows the manual pages (POSIX XCU man).
 *
 *	man [-w] [section] name...
 *	man -k keyword...
 *
 * A page is the file man<section>/<name>.<section> under a directory of
 * MANPATH (a colon-separated list, /usr/share/man when it is not set).
 * Without a section the sections are tried in the order 1, 8, 2, 3, 4,
 * 5, 7, 9 and 6.  -w writes the path of each page instead of the page,
 * and -k writes the NAME line of every page that holds one of the
 * keywords.
 *
 * The page is formatted by the built-in formatter of the man macros.  On
 * a terminal it is shown through the pager named by PAGER (less when it
 * is not set), with bold and underlined words; to a pipe or a file it is
 * written as plain text, 80 columns wide unless COLUMNS says otherwise.
 */

#include "userland/base/man/format.h"

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

/* The directory of the pages when MANPATH is not set. */
#define MAN_DEFAULT_PATH "/usr/share/man"

/* The pager when PAGER is not set or is empty. */
#define MAN_DEFAULT_PAGER "less"

/* The width of a page that goes to a pipe or a file. */
#define MAN_DEFAULT_WIDTH 80

/* How many directories of MANPATH are searched; the rest are ignored. */
#define MAN_PATH_MAX_DIRECTORIES 32

/* How long a path man builds may be. */
#define MAN_PATH_LENGTH 4096

/* How many .so links man follows from one page before it gives up. */
#define MAN_SO_DEPTH 8

/* How long a NAME line may be; the rest of a longer one is cut off. */
#define MAN_NAME_LINE_LENGTH 1024

/*
 * The directories of MANPATH, split out of one copy of the variable.
 *
 * The copy is owned by the list and lives as long as the program; each
 * directory points into it.
 */
struct man_path {
	char *copy;
	const char *directories[MAN_PATH_MAX_DIRECTORIES];
	size_t count;
};

/*
 * The names of the files of one section directory, for -k.
 *
 * The names are read whole so that they can be sorted; the list owns
 * them and frees them when the directory is done.
 */
struct man_names {
	char **names;
	size_t count;
	size_t capacity;
};

/*
 * The sections tried when no section is given, in order.
 *
 * The commands come first, then the administrative commands, the system
 * calls and the library, and then the rest.
 */
static const char *const man_default_sections[] = {
	"1", "8", "2", "3", "4", "5", "7", "9", "6", NULL
};

static int read_man_path(struct man_path *path);
static int look_up(const struct man_path *path, char **operands, int count, int paths);
static int is_section(const char *text);
static int find_page(const struct man_path *path, const char *section, const char *name, char *page, size_t page_size, char *root, size_t root_size);
static int find_page_folded(const struct man_path *path, const char *section, const char *name, char *page, size_t page_size, char *root, size_t root_size);
static int names_equal_folded(const char *left, const char *right);
static int page_root(const char *page, char *root, size_t root_size);
static FILE *open_page(const char *page, const char *root);
static int read_link(FILE *stream, char *target, size_t target_size);
static int link_stays_inside(const char *target);
static int show_pages(const struct man_path *path, const char *section, char **names, int count);
static int show_page(FILE *output, const char *page, const char *root, const struct man_format_options *options);
static int write_paths(const struct man_path *path, const char *section, char **names, int count);
static int search_keywords(const struct man_path *path, char **keywords, int count);
static int search_section(const char *directory, const char *section, char **keywords, int count, int *matched);
static int read_names(const char *directory, struct man_names *names);
static void free_names(struct man_names *names);
static int compare_names(const void *left, const void *right);
static int search_page(const char *file, const char *section, char **keywords, int count);
static int contains_word(const char *text, const char *word);
static unsigned page_width(int terminal);
static void usage(void);

/*
 * Runs man.
 */
int
main(
	int argc,
	char **argv)
{
	struct man_path path;
	int keywords;
	int paths;
	int option;
	int first;
	int count;
	int found;
	int status;

	/* Reads the options. */
	keywords = 0;
	paths = 0;
	for (;;) {
		option = getopt(argc, argv, "kw");
		if (option == -1)
			break;

		/* Keeps the option the letter names. */
		switch (option) {
		case 'k':
			keywords = 1;
			break;
		case 'w':
			paths = 1;
			break;
		default:
			usage();
			return 1;
		}
	}

	/* Every form takes at least one operand, and -k and -w do not go together. */
	first = optind;
	count = argc - first;
	if (count < 1 || (keywords && paths)) {
		usage();
		return 1;
	}

	/* Reads the directories of the pages. */
	found = read_man_path(&path);
	if (found != 0) {
		fprintf(stderr, "man: %s\n", strerror(ENOMEM));
		return 1;
	}

	/* -k searches the NAME lines for the keywords; otherwise the names are looked up. */
	if (keywords) {
		status = search_keywords(&path, argv + first, count);
	} else {
		status = look_up(&path, argv + first, count, paths);
	}

	/* The directories are no longer needed. */
	free(path.copy);

	/* Reports whether everything asked for was found and written. */
	return status;
}

/*
 * Shows the pages of the names, or writes their paths for -w.  A first
 * operand that is a section, with names after it, picks the section.
 */
static int
look_up(
	const struct man_path *path,
	char **operands,
	int count,
	int paths)
{
	const char *section;
	int found;
	int status;

	/* Takes the section off the names when the first operand is one. */
	section = NULL;
	if (count > 1) {
		found = is_section(operands[0]);
		if (found) {
			section = operands[0];
			operands++;
			count--;
		}
	}

	/* -w writes the paths of the pages. */
	if (paths) {
		status = write_paths(path, section, operands, count);
		return status;
	}

	/* Shows the pages. */
	status = show_pages(path, section, operands, count);
	return status;
}

/*
 * Reads MANPATH into its directories; an empty directory between two
 * colons is skipped.  Returns 0, or -1 when memory ran out.
 */
static int
read_man_path(
	struct man_path *path)
{
	const char *value;
	char *cursor;
	char *directory;

	/* The default directory when MANPATH is not set or is empty. */
	value = getenv("MANPATH");
	if (value == NULL || value[0] == '\0')
		value = MAN_DEFAULT_PATH;

	/* Keeps a copy that the directories are cut out of. */
	memset(path, 0, sizeof(*path));
	path->copy = strdup(value);
	if (path->copy == NULL)
		return -1;

	/* Cuts the copy at each colon. */
	cursor = path->copy;
	while (cursor != NULL && path->count < MAN_PATH_MAX_DIRECTORIES) {
		directory = cursor;
		cursor = strchr(cursor, ':');
		if (cursor != NULL) {
			*cursor = '\0';
			cursor++;
		}

		/* An empty directory names nothing. */
		if (directory[0] == '\0')
			continue;

		path->directories[path->count] = directory;
		path->count++;
	}

	/* Succeeded: the directories are read. */
	return 0;
}

/*
 * Tells whether an operand names a section: a digit from 1 to 9, followed
 * by at most three letters or digits (as in 3p).  Returns 1 or 0.
 */
static int
is_section(
	const char *text)
{
	size_t length;

	/* A section starts with the digit of its number. */
	if (text[0] < '1' || text[0] > '9')
		return 0;

	/* The rest is short and made of letters and digits. */
	length = 1;
	while (text[length] != '\0') {
		if (length >= 4)
			return 0;
		if (text[length] >= 'a' && text[length] <= 'z') {
			length++;
			continue;
		}
		if (text[length] >= '0' && text[length] <= '9') {
			length++;
			continue;
		}
		return 0;
	}

	/* The operand names a section. */
	return 1;
}

/*
 * Finds the file of a page, and the directory of MANPATH it lies under.
 *
 * A name with a slash is the path of a page file itself.  Otherwise the
 * sections are tried in turn, each in every directory of MANPATH, and the
 * first page that can be read is the one found.  When no file has exactly
 * the name, the same sections and directories are tried again with the
 * case of ASCII letters ignored.  Returns 0 when the page is found and -1
 * when it is not.
 */
static int
find_page(
	const struct man_path *path,
	const char *section,
	const char *name,
	char *page,
	size_t page_size,
	char *root,
	size_t root_size)
{
	const char *only[2];
	const char *const *sections;
	size_t section_index;
	size_t directory_index;
	int length;
	int readable;
	int rooted;

	/* A name with a slash is a file, whose root is two directories up. */
	if (strchr(name, '/') != NULL) {
		readable = access(name, R_OK);
		if (readable != 0)
			return -1;
		snprintf(page, page_size, "%s", name);
		rooted = page_root(page, root, root_size);
		if (rooted != 0)
			return -1;
		return 0;
	}

	/* The section given, or every section in order. */
	sections = man_default_sections;
	if (section != NULL) {
		only[0] = section;
		only[1] = NULL;
		sections = only;
	}

	/* Tries each section in each directory. */
	for (section_index = 0; sections[section_index] != NULL; section_index++) {
		for (directory_index = 0; directory_index < path->count; directory_index++) {
			/* The page's file in this directory, if the path fits. */
			length = snprintf(page,
					  page_size,
					  "%s/man%s/%s.%s",
					  path->directories[directory_index],
					  sections[section_index],
					  name,
					  sections[section_index]);
			if (length < 0 || (size_t)length >= page_size)
				continue;

			/* The first page that can be read is the one found. */
			readable = access(page, R_OK);
			if (readable == 0) {
				snprintf(root, root_size, "%s", path->directories[directory_index]);
				return 0;
			}
		}
	}

	/* No file has exactly the name; tries again without regard to case. */
	return find_page_folded(path, section, name, page, page_size, root, root_size);
}

/*
 * Finds the file of a page whose name differs from the one asked for only
 * in the case of ASCII letters.  Page names are stored in lower case so
 * that the tree holds no two files whose names differ only in case, which
 * a file system that ignores case cannot hold; this lets a name written
 * in capitals, such as the name of a macro, still find its page.  The
 * sections and directories are tried in the same order as for the exact
 * name, and the first match is the one found.  Returns 0 when the page is
 * found and -1 when it is not.
 */
static int
find_page_folded(
	const struct man_path *path,
	const char *section,
	const char *name,
	char *page,
	size_t page_size,
	char *root,
	size_t root_size)
{
	const char *only[2];
	const char *const *sections;
	size_t section_index;
	size_t directory_index;
	DIR *stream;
	struct dirent *entry;
	char directory[MAN_PATH_LENGTH];
	char wanted[MAN_PATH_LENGTH];
	int length;
	int readable;

	/* The section given, or every section in order. */
	sections = man_default_sections;
	if (section != NULL) {
		only[0] = section;
		only[1] = NULL;
		sections = only;
	}

	/* Tries each section in each directory. */
	for (section_index = 0; sections[section_index] != NULL; section_index++) {
		/* The name of the page's file in this section. */
		length = snprintf(wanted, sizeof(wanted), "%s.%s", name, sections[section_index]);
		if (length < 0 || (size_t)length >= sizeof(wanted))
			continue;

		for (directory_index = 0; directory_index < path->count; directory_index++) {
			/* The directory of the section, if the path fits. */
			length = snprintf(directory,
					  sizeof(directory),
					  "%s/man%s",
					  path->directories[directory_index],
					  sections[section_index]);
			if (length < 0 || (size_t)length >= sizeof(directory))
				continue;
			stream = opendir(directory);
			if (stream == NULL)
				continue;

			/* Looks for an entry that is the wanted name but for its case. */
			for (;;) {
				entry = readdir(stream);
				if (entry == NULL)
					break;
				if (!names_equal_folded(entry->d_name, wanted))
					continue;

				/* The first page that can be read is the one found. */
				length = snprintf(page, page_size, "%s/%s", directory, entry->d_name);
				if (length < 0 || (size_t)length >= page_size)
					continue;
				readable = access(page, R_OK);
				if (readable == 0) {
					closedir(stream);
					snprintf(root, root_size, "%s", path->directories[directory_index]);
					return 0;
				}
			}
			closedir(stream);
		}
	}

	/* No directory holds the page. */
	return -1;
}

/*
 * Tells whether two names are the same, ignoring the case of ASCII
 * letters.  Returns 1 or 0.
 */
static int
names_equal_folded(
	const char *left,
	const char *right)
{
	size_t index;
	unsigned char left_byte;
	unsigned char right_byte;

	for (index = 0;; index++) {
		/* Compares the bytes with ASCII letters folded to lower case. */
		left_byte = (unsigned char)left[index];
		right_byte = (unsigned char)right[index];
		if (left_byte >= 'A' && left_byte <= 'Z')
			left_byte = (unsigned char)(left_byte - 'A' + 'a');
		if (right_byte >= 'A' && right_byte <= 'Z')
			right_byte = (unsigned char)(right_byte - 'A' + 'a');
		if (left_byte != right_byte)
			return 0;

		/* Both names ended together. */
		if (left_byte == '\0')
			return 1;
	}
}

/*
 * Works out the directory of MANPATH a page file lies under: the parent
 * of its man<section> directory.  Returns 0, or -1 when the path is too
 * long.
 */
static int
page_root(
	const char *page,
	char *root,
	size_t root_size)
{
	char *slash;
	int length;

	/* Starts from the page's own path. */
	length = snprintf(root, root_size, "%s", page);
	if (length < 0 || (size_t)length >= root_size)
		return -1;

	/* Drops the file's name, then its section directory. */
	slash = strrchr(root, '/');
	if (slash == NULL) {
		snprintf(root, root_size, ".");
		return 0;
	}
	*slash = '\0';
	slash = strrchr(root, '/');
	if (slash == NULL) {
		snprintf(root, root_size, ".");
		return 0;
	}
	if (slash == root) {
		snprintf(root, root_size, "/");
		return 0;
	}
	*slash = '\0';

	/* Succeeded: root names the directory above the section directory. */
	return 0;
}

/*
 * Opens a page, following a page whose first line is .so to the page it
 * names.  The name is relative to the root, the directory of MANPATH the
 * first page lies under; a name that starts with a slash or has a ".."
 * component is refused, so a link cannot lead out of the manual.  Returns
 * the stream at the start of the page's text, or NULL with errno set.
 */
static FILE *
open_page(
	const char *page,
	const char *root)
{
	char current[MAN_PATH_LENGTH];
	char target[MAN_PATH_LENGTH];
	FILE *stream;
	int depth;
	int linked;
	int length;
	int rewound;
	int inside;

	/* Follows the links, a bounded number of times. */
	snprintf(current, sizeof(current), "%s", page);
	for (depth = 0; depth <= MAN_SO_DEPTH; depth++) {
		/* Opens the page. */
		stream = fopen(current, "r");
		if (stream == NULL)
			return NULL;

		/* A page that is not a link is the one shown, read from its start. */
		linked = read_link(stream, target, sizeof(target));
		if (linked != 0) {
			rewound = fseek(stream, 0L, SEEK_SET);
			if (rewound != 0) {
				fclose(stream);
				return NULL;
			}
			return stream;
		}
		fclose(stream);

		/* A link may only name a page under the root. */
		inside = link_stays_inside(target);
		if (!inside) {
			errno = EINVAL;
			return NULL;
		}

		/* The page linked to, under the root. */
		length = snprintf(current, sizeof(current), "%s/%s", root, target);
		if (length < 0 || (size_t)length >= sizeof(current)) {
			errno = ENAMETOOLONG;
			return NULL;
		}
	}

	/* A chain of links that does not end is refused. */
	errno = ELOOP;
	return NULL;
}

/*
 * Reads the first line of a page and tells whether it is a link: ".so"
 * followed by the name of another page, which is copied to target.
 * Returns 0 for a link and -1 for a page with text of its own.
 */
static int
read_link(
	FILE *stream,
	char *target,
	size_t target_size)
{
	char line[MAN_PATH_LENGTH];
	char *got;
	char *name;
	char *end;
	int compare;

	/* Reads the first line. */
	got = fgets(line, sizeof(line), stream);
	if (got == NULL)
		return -1;

	/* A link starts with .so and a blank. */
	compare = strncmp(line, ".so", 3);
	if (compare != 0)
		return -1;
	if (line[3] != ' ' && line[3] != '\t')
		return -1;

	/* The name runs from the first non-blank to the end of the line. */
	name = line + 3;
	while (*name == ' ' || *name == '\t')
		name++;
	end = name + strlen(name);
	while (end > name) {
		/* Drops the newline and the blanks after the name. */
		if (end[-1] != '\n' &&
		    end[-1] != '\r' &&
		    end[-1] != ' ' &&
		    end[-1] != '\t')
			break;
		end--;
	}
	*end = '\0';

	/* A .so without a name is not a link. */
	if (name[0] == '\0')
		return -1;

	/* Succeeded: target names the page linked to. */
	snprintf(target, target_size, "%s", name);
	return 0;
}

/*
 * Tells whether the target of a .so link stays under the root: it is
 * relative and has no ".." component.  Returns 1 or 0.
 */
static int
link_stays_inside(
	const char *target)
{
	const char *component;

	/* An absolute path leaves the root. */
	if (target[0] == '/')
		return 0;

	/* Looks at each component between the slashes. */
	component = target;
	while (*component != '\0') {
		/* A ".." component climbs out of the directory it is in. */
		if (component[0] == '.' && component[1] == '.') {
			if (component[2] == '/' || component[2] == '\0')
				return 0;
		}

		/* Moves past the component and its slash. */
		while (*component != '\0' && *component != '/')
			component++;
		while (*component == '/')
			component++;
	}

	/* The target stays under the root. */
	return 1;
}

/*
 * Shows the pages of the names, through the pager on a terminal.
 * Returns 0 when every page was shown and 1 otherwise.
 */
static int
show_pages(
	const struct man_path *path,
	const char *section,
	char **names,
	int count)
{
	struct man_format_options options;
	char page[MAN_PATH_LENGTH];
	char root[MAN_PATH_LENGTH];
	const char *pager;
	FILE *output;
	FILE *pipe_stream;
	int terminal;
	int index;
	int found;
	int shown;
	int closed;
	int status;

	/* On a terminal the page has marks and goes through the pager. */
	terminal = isatty(STDOUT_FILENO);
	options.width = page_width(terminal);
	options.style = MAN_FORMAT_PLAIN;
	if (terminal)
		options.style = MAN_FORMAT_OVERSTRIKE;

	/*
	 * A pager that quits before the end closes the pipe; man then stops
	 * writing quietly instead of being killed by the signal.
	 */
	signal(SIGPIPE, SIG_IGN);

	/* Starts the pager, or writes straight to the output when it cannot start. */
	output = stdout;
	pipe_stream = NULL;
	if (terminal) {
		pager = getenv("PAGER");
		if (pager == NULL || pager[0] == '\0')
			pager = MAN_DEFAULT_PAGER;
		fflush(stdout);
		pipe_stream = popen(pager, "w");
		if (pipe_stream != NULL)
			output = pipe_stream;
	}

	/* Shows each page in turn. */
	status = 0;
	for (index = 0; index < count; index++) {
		/* Finds the page. */
		found = find_page(path, section, names[index], page, sizeof(page), root, sizeof(root));
		if (found != 0) {
			if (section != NULL) {
				fprintf(stderr, "man: no entry for %s in section %s of the manual\n", names[index], section);
			} else {
				fprintf(stderr, "man: no entry for %s in the manual\n", names[index]);
			}
			status = 1;
			continue;
		}

		/* Formats it to the output. */
		shown = show_page(output, page, root, &options);
		if (shown != 0) {
			status = 1;
			break;
		}
	}

	/* Waits for the pager to end. */
	if (pipe_stream != NULL) {
		closed = pclose(pipe_stream);
		if (closed == -1)
			status = 1;
		return status;
	}

	/* A write error on the output is a failure too. */
	closed = fflush(stdout);
	if (closed != 0 && errno != EPIPE) {
		fprintf(stderr, "man: %s\n", strerror(errno));
		status = 1;
	}

	/* Reports whether every page was shown. */
	return status;
}

/*
 * Formats one page to the output.  Returns 0, or 1 when the page could
 * not be read or the output could not be written.
 */
static int
show_page(
	FILE *output,
	const char *page,
	const char *root,
	const struct man_format_options *options)
{
	FILE *input;
	int formatted;
	int saved_errno;

	/* Opens the page, following a .so link. */
	input = open_page(page, root);
	if (input == NULL) {
		fprintf(stderr, "man: %s: %s\n", page, strerror(errno));
		return 1;
	}

	/* Formats it. */
	errno = 0;
	formatted = man_format_page(input, output, options);
	saved_errno = errno;
	fclose(input);

	/* A pager that quit early is not an error; anything else is reported. */
	if (formatted != 0 && saved_errno == EPIPE)
		return 1;
	if (formatted != 0) {
		fprintf(stderr, "man: %s: %s\n", page, strerror(saved_errno));
		return 1;
	}

	/* Succeeded: the page is written. */
	return 0;
}

/*
 * Writes the path of each name's page, one per line.  Returns 0 when every
 * page was found and 1 otherwise.
 */
static int
write_paths(
	const struct man_path *path,
	const char *section,
	char **names,
	int count)
{
	char page[MAN_PATH_LENGTH];
	char root[MAN_PATH_LENGTH];
	int index;
	int found;
	int status;

	/* Finds each page and writes its path. */
	status = 0;
	for (index = 0; index < count; index++) {
		found = find_page(path, section, names[index], page, sizeof(page), root, sizeof(root));
		if (found != 0) {
			fprintf(stderr, "man: no entry for %s in the manual\n", names[index]);
			status = 1;
			continue;
		}
		printf("%s\n", page);
	}

	/* Reports whether every page was found. */
	return status;
}

/*
 * Writes the NAME line of every page that holds one of the keywords.
 * Returns 0 when at least one page matched and 1 otherwise.
 */
static int
search_keywords(
	const struct man_path *path,
	char **keywords,
	int count)
{
	char directory[MAN_PATH_LENGTH];
	size_t directory_index;
	size_t section_index;
	int matched;
	int length;

	/* Searches each directory, section by section. */
	matched = 0;
	for (directory_index = 0; directory_index < path->count; directory_index++) {
		for (section_index = 0; man_default_sections[section_index] != NULL; section_index++) {
			length = snprintf(directory,
					  sizeof(directory),
					  "%s/man%s",
					  path->directories[directory_index],
					  man_default_sections[section_index]);
			if (length < 0 || (size_t)length >= sizeof(directory))
				continue;
			search_section(directory, man_default_sections[section_index], keywords, count, &matched);
		}
	}

	/* No page matched any keyword. */
	if (!matched) {
		fprintf(stderr, "man: nothing appropriate\n");
		return 1;
	}

	/* Succeeded: at least one page matched. */
	return 0;
}

/*
 * Searches the pages of one section directory, in the order of their
 * names.  A directory that does not exist has no pages.  Returns 0, or -1
 * when memory ran out.
 */
static int
search_section(
	const char *directory,
	const char *section,
	char **keywords,
	int count,
	int *matched)
{
	struct man_names names;
	char file[MAN_PATH_LENGTH];
	size_t index;
	int length;
	int listed;
	int hit;

	/* Reads the names of the files. */
	listed = read_names(directory, &names);
	if (listed != 0)
		return -1;

	/* Searches each page. */
	for (index = 0; index < names.count; index++) {
		length = snprintf(file, sizeof(file), "%s/%s", directory, names.names[index]);
		if (length < 0 || (size_t)length >= sizeof(file))
			continue;
		hit = search_page(file, section, keywords, count);
		if (hit)
			*matched = 1;
	}
	free_names(&names);

	/* Succeeded: the directory is searched. */
	return 0;
}

/*
 * Reads and sorts the names of the files of a directory, leaving out the
 * hidden ones.  A directory that cannot be opened gives no names.
 * Returns 0, or -1 when memory ran out.
 */
static int
read_names(
	const char *directory,
	struct man_names *names)
{
	DIR *stream;
	struct dirent *entry;
	char **grown;
	char *name;
	size_t capacity;

	/* Starts with no names. */
	memset(names, 0, sizeof(*names));
	stream = opendir(directory);
	if (stream == NULL)
		return 0;

	/* Keeps each name. */
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;

		/* A hidden file, and the directory and its parent, are not pages. */
		if (entry->d_name[0] == '.')
			continue;

		/* Grows the list when it is full. */
		if (names->count == names->capacity) {
			capacity = names->capacity * 2;
			if (capacity == 0)
				capacity = 64;
			grown = realloc(names->names, capacity * sizeof(*grown));
			if (grown == NULL) {
				closedir(stream);
				free_names(names);
				return -1;
			}
			names->names = grown;
			names->capacity = capacity;
		}

		/* Copies the name. */
		name = strdup(entry->d_name);
		if (name == NULL) {
			closedir(stream);
			free_names(names);
			return -1;
		}
		names->names[names->count] = name;
		names->count++;
	}
	closedir(stream);

	/* Sorts the names so that the pages are listed in a fixed order. */
	if (names->count > 1)
		qsort(names->names, names->count, sizeof(*names->names), compare_names);

	/* Succeeded: the names are read. */
	return 0;
}

/* Frees the names of a directory. */
static void
free_names(
	struct man_names *names)
{
	size_t index;

	/* Frees each name, then the list. */
	for (index = 0; index < names->count; index++)
		free(names->names[index]);
	free(names->names);
	memset(names, 0, sizeof(*names));
}

/* Orders two file names for qsort. */
static int
compare_names(
	const void *left,
	const void *right)
{
	const char *const *left_name;
	const char *const *right_name;
	int order;

	/* Compares the names byte by byte. */
	left_name = left;
	right_name = right;
	order = strcmp(*left_name, *right_name);
	return order;
}

/*
 * Writes the NAME line of one page when it holds one of the keywords.
 * A page that is a .so link is left out: the page it links to is listed
 * under its own name.  Returns 1 when the page matched and 0 otherwise.
 */
static int
search_page(
	const char *file,
	const char *section,
	char **keywords,
	int count)
{
	char line[MAN_NAME_LINE_LENGTH];
	char target[MAN_PATH_LENGTH];
	FILE *stream;
	char *separator;
	int index;
	int found;
	int linked;
	int rewound;
	int hit;

	/* Opens the page. */
	stream = fopen(file, "r");
	if (stream == NULL)
		return 0;

	/* A link has no NAME line of its own. */
	linked = read_link(stream, target, sizeof(target));
	if (linked == 0) {
		fclose(stream);
		return 0;
	}
	rewound = fseek(stream, 0L, SEEK_SET);
	if (rewound != 0) {
		fclose(stream);
		return 0;
	}

	/* Reads the NAME line. */
	found = man_format_name_line(stream, line, sizeof(line));
	fclose(stream);
	if (found != 0)
		return 0;

	/* Looks for any of the keywords in it. */
	hit = 0;
	for (index = 0; index < count; index++) {
		found = contains_word(line, keywords[index]);
		if (found) {
			hit = 1;
			break;
		}
	}
	if (!hit)
		return 0;

	/* Writes the names with the section, then the description. */
	separator = strstr(line, " - ");
	if (separator != NULL) {
		*separator = '\0';
		printf("%s (%s) - %s\n", line, section, separator + 3);
	} else {
		printf("%s (%s)\n", line, section);
	}

	/* The page matched. */
	return 1;
}

/*
 * Tells whether a text holds a word, ignoring the case of ASCII letters.
 * Returns 1 or 0.
 */
static int
contains_word(
	const char *text,
	const char *word)
{
	size_t start;
	size_t index;
	unsigned char text_byte;
	unsigned char word_byte;

	/* An empty word is in every text. */
	if (word[0] == '\0')
		return 1;

	/* Tries the word at each position of the text. */
	for (start = 0; text[start] != '\0'; start++) {
		for (index = 0; word[index] != '\0'; index++) {
			/* Compares the bytes with ASCII letters folded to lower case. */
			text_byte = (unsigned char)text[start + index];
			word_byte = (unsigned char)word[index];
			if (text_byte >= 'A' && text_byte <= 'Z')
				text_byte = (unsigned char)(text_byte - 'A' + 'a');
			if (word_byte >= 'A' && word_byte <= 'Z')
				word_byte = (unsigned char)(word_byte - 'A' + 'a');
			if (text_byte != word_byte)
				break;
		}

		/* The whole word matched here. */
		if (word[index] == '\0')
			return 1;
	}

	/* The word is not in the text. */
	return 0;
}

/*
 * Works out the width of the page: COLUMNS when it holds a number, the
 * width of the terminal, or 80 columns.
 */
static unsigned
page_width(
	int terminal)
{
	struct winsize size;
	const char *columns;
	char *end;
	unsigned long value;
	int asked;

	/* COLUMNS overrides the width the system reports. */
	columns = getenv("COLUMNS");
	if (columns != NULL && columns[0] != '\0') {
		value = strtoul(columns, &end, 10);
		if (*end == '\0' && value > 0 && value < 1000)
			return (unsigned)value;
	}

	/* A terminal says how wide it is. */
	if (terminal) {
		memset(&size, 0, sizeof(size));
		asked = ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
		if (asked == 0 && size.ws_col > 0)
			return size.ws_col;
	}

	/* A pipe, a file, or a terminal that does not say. */
	return MAN_DEFAULT_WIDTH;
}

/* Writes how man is used. */
static void
usage(void)
{
	/* Both forms of the command line. */
	fprintf(stderr, "usage: man [-w] [section] name ...\n");
	fprintf(stderr, "       man -k keyword ...\n");
}
