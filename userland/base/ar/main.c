/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD ar userland command.
 */

#include "userland/base/common/archive.h"
#include "userland/base/common/command.h"
#include "userland/base/cc/lib/zc_args.h"

#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "include/kern/os-name.h"

static const char *program = "ar";

static int run_ar(int argc, char **argv);
static void usage(void);
static void error_path(const char *path);
static int selected(const struct archive_member *member, int argc, char **argv);
static int take_operand(const struct archive_member *member, int argc, char **argv, unsigned char *taken);
static int delete_members(struct archive_file *archive, int argc, char **argv, int verbose);
static ssize_t replaceable(const struct archive_file *archive, const char *name, size_t added_first, size_t added_end, const unsigned char *claimed, size_t *original);
static void verbose_name(const struct archive_member *member);
static int print_member(const struct archive_member *member);
static int extract_member(const struct archive_member *member, int verbose);
static void remove_at(struct archive_file *archive, size_t index);
static void member_release(struct archive_member *member);
static int move_members(struct archive_file *archive, const char *anchor, int after, int argc, char **argv, int verbose);
static size_t position(const struct archive_file *archive, const char *name, int after);
static int read_regular(const char *path, struct archive_member *member);
static int insert(struct archive_file *archive, size_t index, struct archive_member *member);
static void make_deterministic(struct archive_file *archive);

/*
 * Runs the ar command.
 */
int
main(
	int argc,
	char **argv)
{
	struct zc_args args;
	char message[1024];
	int status;

	/* Uses the locale from the environment for archive timestamp formatting. */
	(void)setlocale(LC_ALL, "");

	/* The @file arguments are read before anything is made of the words. */
	status = zc_args_expand(&args, argc, argv, message, sizeof(message));
	if (status != 0) {
		fprintf(stderr, "%s: %s\n", program, message);

		/* Reports operation failure. */
		return 1;
	}

	/* Runs the command on the arguments. */
	status = run_ar(args.count, args.values);
	zc_args_free(&args);

	/* Reports the status of the command. */
	return status;
}

/* Runs the command on the arguments with their files read: the exit status. */
static int
run_ar(
	int argc,
	char **argv)
{
	struct archive_member *member_local;
	struct archive_member member_local1;
	int moved;
	ssize_t found;
	size_t target;
	size_t added_first;
	size_t original;
	unsigned char *claimed;
	unsigned char *taken;
	size_t i_index_for;
	struct archive_file archive = {0};
	char operation;
	const char *position_name;
	const char *options;
	const char *archive_path;
	int after, before, create_silent, update, verbose;
	int modify, failed;
	int created;
	int deterministic;
	int index_status;
	int argi;
	int dashed;
	int output_status;

	operation = 0;
	position_name = NULL;
	after = 0;
	before = 0;
	create_silent = 0;
	update = 0;
	verbose = 0;
	modify = 0;
	created = 0;
	failed = 0;
	deterministic = 1;
	argi = 1;

	/* Writes the version and exits when --version is requested. */
	if (argc >= 2 && strcmp(argv[1], "--version") == 0) {
		printf("ar (" ZEDBSD_OS_NAME ") 1.0\n");
		output_status = command_finish_output(0);

		/* Reports whether the version was written. */
		return output_status;
	}

	/* Validates the command-line arguments. */
	if (argc < 3) {
		usage();

		/* Reports operation failure. */
		return 2;
	}

	/*
	 * A first word without a leading dash is the key of the operation and
	 * its modifiers.  With a dash, every word of dashed options before the
	 * operands is read, so that "-r -c" is "-rc".
	 */
	dashed = argv[1][0] == '-';
	do {
		/* Handles the end of the options. */
		if (dashed && !strcmp(argv[argi], "--")) {
			argi++;
			break;
		}
		options = argv[argi++] + dashed;
		for (; *options; options++) {
			/* Dispatch the selected command-line option. */
			switch (*options) {
			case 'a':
				after = 1;
				break;
			case 'b':
			case 'i':
				before = 1;
				break;
			case 'c':
				create_silent = 1;
				break;
			case 'u':
				update = 1;
				break;
			case 'D':
				deterministic = 1;
				break;
			case 'U':
				deterministic = 0;
				break;
			case 'v':
				verbose = 1;
				break;
			case 'V':
				puts(ZEDBSD_OS_NAME " ar 1");
				output_status = command_finish_output(0);

				/* Reports whether the version was written. */
				return output_status;
			case 's':
				/* Validates the selected operation. */
				if (!operation)
					operation = 's';
				break;
			case 'd':
			case 'm':
			case 'p':
			case 'q':
			case 'r':
			case 't':
			case 'x':
				/* Validates the selected operation. */
				if (operation && operation != 's') {
					usage();

					/* Reports operation failure. */
					return 2;
				}
				operation = *options;
				break;
			default:
				usage();

				/* Reports operation failure. */
				return 2;
			}
		}
	} while (dashed && argi < argc && argv[argi][0] == '-' &&
		 argv[argi][1] != '\0');

	/* Validates the selected operation. */
	if (!operation ||
	    ((after || before) && operation != 'm' && operation != 'r')) {
		usage();

		/* Reports operation failure. */
		return 2;
	}

	/* Handles the after condition. */
	if (after || before) {
		/* Validates the command-line arguments. */
		if (argi >= argc) {
			usage();

			/* Reports operation failure. */
			return 2;
		}
		position_name = archive_basename(argv[argi++]);
	}

	/* Validates the command-line arguments. */
	if (argi >= argc) {
		usage();

		/* Reports operation failure. */
		return 2;
	}
	archive_path = argv[argi++];

	/* Handles the archive read condition. */
	if (archive_read(archive_path, &archive)) {
		/* Handles the reported system error. */
		if (errno != ENOENT || (operation != 'q' && operation != 'r' &&
					operation != 's')) {
			error_path(archive_path);

			/* Reports operation failure. */
			return 1;
		}
		memset(&archive, 0, sizeof(archive));
		created = 1;

		/* Handles the create silent condition. */
		if (!create_silent) {
			fprintf(stderr, "%s: creating %s\n", program,
				archive_path);
		}
	}

	/* Validates the selected operation. */
	if (operation == 't' || operation == 'p' || operation == 'x') {
		/* Marks the operands that already selected a member. */
		taken = calloc(argc > argi ? (size_t)(argc - argi) : 1U,
			       sizeof(*taken));
		if (taken == NULL) {
			error_path(archive_path);
			archive_free(&archive);

			/* Reports operation failure. */
			return 1;
		}

		/* Process each remaining element. */
		for (i_index_for = 0; i_index_for < archive.count; i_index_for++) {
			member_local = &archive.members[i_index_for];

			/* Skips the symbol table. */
			if (member_local->special)
				continue;

			/* Skips a member no operand selects. */
			if (!take_operand(member_local, argc - argi, argv + argi,
					  taken))
				continue;

			/* Validates the selected operation. */
			if (operation == 't') {
				/* Handles the verbose condition. */
				if (verbose)
					verbose_name(member_local);
				else
					puts(member_local->name);
			} else if (operation == 'p') {
				/* Handles the verbose condition. */
				if (verbose)
					printf("\n<%s>\n\n", member_local->name);

				/* Handles the print member condition. */
				if (print_member(member_local)) {
					error_path(member_local->name);
					failed = 1;
				}
			} else if (extract_member(member_local, verbose)) {
				error_path(member_local->name);
				failed = 1;
			}
		}
		free(taken);
		archive_free(&archive);

		/* A failure, the write of a member included, was reported already. */
		if (failed)
			return failed;

		/* Writes the list out, reporting output that could not be written. */
		output_status = command_finish_output(0);

		/* Reports whether the output was written. */
		return output_status;
	}

	/*
	 * Symbol tables become stale after any mutation.  Drop them; the zedBSD
	 * static linker accepts archives without an index and ar -s remains an
	 * explicit, deterministic rewrite operation.
	 */

	archive_drop_special_members(&archive);

	/* Validates the selected operation. */
	if (operation == 'd') {
		/* Deletes one member for each operand. */
		if (delete_members(&archive, argc - argi, argv + argi, verbose))
			modify = 1;
	} else if (operation == 'm') {
		moved = move_members(&archive, position_name, after,
			 argc - argi, argv + argi, verbose);

		/* Handles the moved condition. */
		if (moved < 0) {
			error_path(position_name ? position_name
						 : archive_path);
			failed = 1;
		} else if (moved)
			modify = 1;
	} else if (operation == 'q' || operation == 'r') {
		target = position_name
		    ? position(&archive, position_name, after)
		    : archive.count;
		added_first = target;

		/*
		 * Marks, by the member's place before this command, the
		 * members an operand already replaced, so that several
		 * operands with one name each take a member of their own.
		 */
		claimed = calloc(archive.count ? archive.count : 1U,
				 sizeof(*claimed));
		if (claimed == NULL) {
			error_path(archive_path);
			archive_free(&archive);

			/* Reports operation failure. */
			return 1;
		}

		/* Process each remaining command-line operand. */
		for (; argi < argc; argi++) {
			found = -1;

			/* Validates the command-line arguments. */
			if (read_regular(argv[argi], &member_local1)) {
				error_path(argv[argi]);
				failed = 1;
				continue;
			}

			/* Validates the selected operation. */
			if (operation == 'r') {
				found = replaceable(&archive, member_local1.name,
						    added_first, target, claimed,
						    &original);
			}

			/* Claims the member this operand replaces or keeps. */
			if (found >= 0)
				claimed[original] = 1;

			/* Handles the found condition. */
			if (found >= 0 && update &&
			    archive.members[found].mtime >= member_local1.mtime) {
				member_release(&member_local1);
				continue;
			}

			/* Handles the found condition. */
			if (found >= 0) {
				member_release(&archive.members[found]);
				archive.members[found] = member_local1;
			} else if (insert(&archive, target++, &member_local1)) {
				error_path(archive_path);
				member_release(&member_local1);
				failed = 1;
				break;
			}

			/* Handles the verbose condition. */
			if (verbose) {
				printf("%c - %s\n", found >= 0 ? 'r' : 'a',
				       argv[argi]);
			}
			modify = 1;
		}
		free(claimed);
	} else if (operation == 's') {
		modify = 1;
	}

	/* An archive this command creates is written even with no member, as an empty archive. */
	if (created && !failed)
		modify = 1;

	/* Rebuilds the symbol index after a change. */
	index_status = 0;
	if (modify)
		index_status = archive_build_symbol_index(&archive);

	/* Handles a failed build symbol index operation. */
	if (index_status != 0) {
		error_path(archive_path);
		failed = 1;
		modify = 0;
	}

	/* Writes the members without the time and the owner when asked. */
	if (deterministic && (modify || operation == 's'))
		make_deterministic(&archive);

	/* Handles a failed archive write atomic operation. */
	if ((modify || operation == 's') &&
	    archive_write_atomic(archive_path, &archive)) {
		error_path(archive_path);
		failed = 1;
	}
	archive_free(&archive);

	/* Writes the notes of -v out, reporting output that could not be written. */
	failed = command_finish_output(failed);

	/* Returns the computed result. */
	return failed;
}

/*
 * Gives every member of the archive the time 0, the owner 0:0 and the mode
 * 0644, so that the same members always make the same archive.
 */
static void
make_deterministic(
	struct archive_file *archive)
{
	struct archive_member *member;
	size_t i_index_for;

	/* Process each member. */
	for (i_index_for = 0; i_index_for < archive->count; i_index_for++) {
		member = &archive->members[i_index_for];

		/* Leaves the special members to the writer. */
		if (member->special)
			continue;
		member->mtime = 0;
		member->uid = 0;
		member->gid = 0;
		member->mode = 0644;
	}
}

/* Supports the usage operation. */
static void
usage(
	void)
{
	fprintf(
	    stderr,
	    "usage: ar -[abcDiUuVv] -[dmpqrstx] [position] archive [file ...]\n");
}

/* Supports the error path operation. */
static void
error_path(
	const char *path)
{
	fprintf(stderr, "%s: %s: %s\n", program, path, strerror(errno));
}

/* Supports the selected operation. */
static int
selected(
	const struct archive_member *member,
	int argc,
	char **argv)
{
	int i_index_for;

	/* Validates the command-line arguments. */
	if (!argc)
		return 1;

	/* Process each remaining command-line operand. */
	for (i_index_for = 0; i_index_for < argc; i_index_for++) {
		/* Handles the selected command-line operation. */
		if (!strcmp(member->name, archive_basename(argv[i_index_for])))
			return 1;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Selects a member for -t, -p and -x.  With no operand every member is
 * selected.  Otherwise each operand selects one member, the first one with
 * its name that an earlier operand did not select, as BSD, GNU and LLVM ar
 * do: "x.o" given twice selects both members named x.o, given once only the
 * first.
 */
static int
take_operand(
	const struct archive_member *member,
	int argc,
	char **argv,
	unsigned char *taken)
{
	int operand_for;

	/* Selects every member when no operand is given. */
	if (!argc)
		return 1;

	/* Takes the first operand with the member's name not yet taken. */
	for (operand_for = 0; operand_for < argc; operand_for++) {
		/* Skips an operand that already selected a member. */
		if (taken[operand_for])
			continue;

		/* Selects the member with the operand's name. */
		if (!strcmp(member->name, archive_basename(argv[operand_for]))) {
			taken[operand_for] = 1;

			/* Reports that the member is selected. */
			return 1;
		}
	}

	/* Reports that no operand selects the member. */
	return 0;
}

/*
 * Deletes, for each operand, the first member with its name, as BSD, GNU and
 * LLVM ar do: an archive with two members of one name keeps the second when
 * the name is given once.  Returns whether a member was deleted.
 */
static int
delete_members(
	struct archive_file *archive,
	int argc,
	char **argv,
	int verbose)
{
	const char *name;
	size_t index_for;
	int operand_for;
	int deleted;

	deleted = 0;

	/* Deletes the first member named by each operand. */
	for (operand_for = 0; operand_for < argc; operand_for++) {
		name = archive_basename(argv[operand_for]);

		/* Finds the first member with the operand's name. */
		for (index_for = 0; index_for < archive->count; index_for++) {
			/* Stops at the member with the operand's name. */
			if (!strcmp(archive->members[index_for].name, name))
				break;
		}

		/* Skips an operand no member has the name of. */
		if (index_for == archive->count)
			continue;

		/* Handles the verbose condition. */
		if (verbose)
			printf("d - %s\n", archive->members[index_for].name);
		remove_at(archive, index_for);
		deleted = 1;
	}

	/* Returns the computed result. */
	return deleted;
}

/*
 * Finds the member an -r operand named name replaces: the first member that
 * was in the archive before this command and that no earlier operand
 * replaced.  The members this command added sit at [added_first, added_end)
 * and are never replaced, so two operands with one basename both stay, as
 * BSD, GNU and LLVM ar keep them.  Stores the member's place before this
 * command in *original and returns its index, or returns -1.
 */
static ssize_t
replaceable(
	const struct archive_file *archive,
	const char *name,
	size_t added_first,
	size_t added_end,
	const unsigned char *claimed,
	size_t *original)
{
	size_t index_for;
	size_t before;

	/* Searches the members that were in the archive before this command. */
	for (index_for = 0; index_for < archive->count; index_for++) {
		/* Skips the members this command added. */
		if (index_for >= added_first && index_for < added_end)
			continue;

		/* Maps the index to the member's place before this command. */
		before = index_for;
		if (index_for >= added_end)
			before = index_for - (added_end - added_first);

		/* Skips a member an earlier operand already replaced. */
		if (claimed[before])
			continue;

		/* Selects the member with the operand's name. */
		if (!strcmp(archive->members[index_for].name, name)) {
			*original = before;

			/* Returns the computed result. */
			return (ssize_t)index_for;
		}
	}

	/* Reports that no member is replaced. */
	return -1;
}

/* Supports the verbose name operation. */
static void
verbose_name(
	const struct archive_member *member)
{
	size_t i_index_for;
	char modes[10] = "---------";
	static const unsigned bits[] = {0400, 0200, 0100, 0040, 0020,
					0010, 0004, 0002, 0001};
	static const char chars[] = "rwxrwxrwx";
	char date[32];
	struct tm fields;
	time_t when;

	/* Process each remaining element. */
	for (i_index_for = 0; i_index_for < 9; i_index_for++) {
		/* Handles the member condition. */
		if (member->mode & bits[i_index_for])
			modes[i_index_for] = chars[i_index_for];
	}

	/* Formats the modification time as month, day, time and year. */
	when = (time_t)member->mtime;
	if (localtime_r(&when, &fields) == NULL ||
	    strftime(date, sizeof(date), "%b %e %H:%M %Y", &fields) == 0)
		snprintf(date, sizeof(date), "%llu",
			 (unsigned long long)member->mtime);
	printf("%s %u/%u %10zu %s %s\n", modes, member->uid, member->gid,
	       member->size, date, member->name);
}

/* Supports the print member operation. */
static int
print_member(
	const struct archive_member *member)
{
	ssize_t n;
	size_t done;

	/* Process each remaining element. */
	done = 0;
	while (done < member->size) {
		n = write(STDOUT_FILENO, member->data + done,
				  member->size - done);

		/* Handles the reported system error. */
		if (n < 0 && errno == EINTR)
			continue;

		/* Checks the current item count. */
		if (n <= 0)
			return -1;
		done += (size_t)n;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the extract member operation. */
static int
extract_member(
	const struct archive_member *member,
	int verbose)
{
	int saved;
	int saved_local;
	ssize_t count;
	size_t done_for;
	const char *name;
	int fd;

	name = archive_basename(member->name);

	/* Validates the current name. */
	if (!*name || strcmp(name, member->name) || !strcmp(name, ".") ||
	    !strcmp(name, "..")) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, member->mode & 0777);

	/* Checks the file descriptor. */
	if (fd < 0)
		return -1;

	/* Handles a failed fchmod operation. */
	if (fchmod(fd, member->mode & 07777)) {
		saved_local = errno;
		(void)close(fd);
		errno = saved_local;

		/* Reports operation failure. */
		return -1;
	}

	/* Process each remaining element. */
	for (done_for = 0; done_for < member->size;) {
		count = write(fd, member->data + done_for, member->size - done_for);

		/* Handles the reported system error. */
		if (count < 0 && errno == EINTR)
			continue;

		/* Checks the remaining item count. */
		if (count <= 0) {
			saved = count == 0 ? EIO : errno;

			(void)close(fd);
			errno = saved;

			/* Reports operation failure. */
			return -1;
		}
		done_for += (size_t)count;
	}

	/* Handles a failed close operation. */
	if (close(fd) != 0)
		return -1;

	/* Handles the verbose condition. */
	if (verbose)
		printf("x - %s\n", name);

	/* Reports successful completion. */
	return 0;
}

/* Supports the remove at operation. */
static void
remove_at(
	struct archive_file *archive,
	size_t index)
{
	member_release(&archive->members[index]);
	memmove(archive->members + index, archive->members + index + 1,
		(archive->count - index - 1) * sizeof(*archive->members));
	archive->count--;
}

/* Supports the member release operation. */
static void
member_release(
	struct archive_member *member)
{
	free(member->name);
	free(member->data);
	memset(member, 0, sizeof(*member));
}

/* Supports the move members operation. */
static int
move_members(
	struct archive_file *archive,
	const char *anchor,
	int after,
	int argc,
	char **argv,
	int verbose)
{
	size_t index_for;
	size_t index_for1;
	struct archive_member *ordered;
	struct archive_member *moved;
	size_t kept_count;
	size_t moved_count;
	size_t target;

	kept_count = 0;
	moved_count = 0;

	ordered =
	    calloc(archive->count ? archive->count : 1U, sizeof(*ordered));
	moved = calloc(archive->count ? archive->count : 1U, sizeof(*moved));

	/* Handles the ordered availability. */
	if (ordered == NULL || moved == NULL) {
		free(ordered);
		free(moved);

		/* Reports operation failure. */
		return -1;
	}

	/* Process each remaining element. */
	for (index_for = 0; index_for < archive->count; index_for++) {
		/* Validates the command-line arguments. */
		if (selected(&archive->members[index_for], argc, argv)) {
			moved[moved_count++] = archive->members[index_for];

			/* Handles the verbose condition. */
			if (verbose) {
				printf("m - %s\n",
				       archive->members[index_for].name);
			}
		} else {
			ordered[kept_count++] = archive->members[index_for];
		}
	}
	free(archive->members);
	archive->members = ordered;
	archive->count = kept_count;

	/* Handles the anchor availability. */
	if (anchor != NULL) {
		target = position(archive, anchor, after);

		/* Handles the target condition. */
		if (target == archive->count &&
		    (archive->count == 0U ||
		     strcmp(archive->members[archive->count - 1U].name,
			    anchor) != 0)) {
			errno = EINVAL;
			goto fail;
		}
	} else {
		target = archive->count;
	}
	memmove(ordered + target + moved_count, ordered + target,
		(kept_count - target) * sizeof(*ordered));
	memcpy(ordered + target, moved, moved_count * sizeof(*moved));
	archive->count += moved_count;
	free(moved);

	/* Returns the computed result. */
	return moved_count != 0U;

fail:

	/* Process each remaining element. */
	for (index_for1 = 0; index_for1 < moved_count; index_for1++)
		member_release(&moved[index_for1]);
	free(moved);

	/* Reports operation failure. */
	return -1;
}

/* Supports the position operation. */
static size_t
position(
	const struct archive_file *archive,
	const char *name,
	int after)
{
	size_t i_index_for;

	/* Process each remaining element. */
	for (i_index_for = 0; i_index_for < archive->count; i_index_for++) {
		/* Handles the archive condition. */
		if (!archive->members[i_index_for].special &&
		    !strcmp(archive->members[i_index_for].name, name))

			/* Returns the computed result. */
			return i_index_for + (after != 0);
	}

	/* Returns the computed result. */
	return archive->count;
}

/* Supports the read regular operation. */
static int
read_regular(
	const char *path,
	struct archive_member *member)
{
	ssize_t n;
	int saved;
	struct stat st;
	size_t done;
	int fd;

	done = 0;
	fd = open(path, O_RDONLY);

	memset(member, 0, sizeof(*member));

	/* Handles a failed fstat operation. */
	if (fd < 0 || fstat(fd, &st))
		goto fail;

	/* Handles a failed S ISREG operation. */
	if (!S_ISREG(st.st_mode) || st.st_size < 0 ||
	    (uintmax_t)st.st_size > SIZE_MAX) {
		errno = EINVAL;
		goto fail;
	}
	member->name = strdup(archive_basename(path));
	member->data = malloc(st.st_size ? (size_t)st.st_size : 1);

	/* Handles the member condition. */
	if (!member->name || !member->data)
		goto fail;

	/* Process each remaining element. */
	while (done < (size_t)st.st_size) {
		n = read(fd, member->data + done, (size_t)st.st_size - done);

		/* Handles the reported system error. */
		if (n < 0 && errno == EINTR)
			continue;

		/* Checks the current item count. */
		if (n <= 0) {
			/* Checks the current item count. */
			if (!n)
				errno = EIO;
			goto fail;
		}
		done += (size_t)n;
	}
	close(fd);
	member->size = (size_t)st.st_size;
	member->mtime = (uint64_t)st.st_mtime;
	member->uid = st.st_uid;
	member->gid = st.st_gid;
	member->mode = st.st_mode & 07777;

	/* Reports successful completion. */
	return 0;
fail:

saved = errno;

/* Checks the file descriptor. */
if (fd >= 0)
	close(fd);
member_release(member);
errno = saved;

/* Reports operation failure. */
return -1;
}

/* Supports the insert operation. */
static int
insert(
	struct archive_file *archive,
	size_t index,
	struct archive_member *member)
{
	struct archive_member *members;

	/* Checks the current index. */
	if (index > archive->count ||
	    archive->count == SIZE_MAX / sizeof(*members)) {
		errno = EOVERFLOW;

		/* Reports operation failure. */
		return -1;
	}
	members =
	    realloc(archive->members, (archive->count + 1) * sizeof(*members));

	/* Handles the members condition. */
	if (!members)
		return -1;
	archive->members = members;
	memmove(members + index + 1, members + index,
		(archive->count - index) * sizeof(*members));
	members[index] = *member;
	archive->count++;
	memset(member, 0, sizeof(*member));

	/* Reports successful completion. */
	return 0;
}
