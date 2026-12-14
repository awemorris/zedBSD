/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD pax userland command.
 *
 * Write mode (-w) archives the named files and what lies under each
 * directory, in ustar or pax format.  Two options make the archive
 * reproducible from a tree whose owner, and whose directory order, the
 * builder does not control:
 *
 *   -d  A directory operand, or a directory named on standard input, is
 *       written as that entry only; nothing under it is visited.  The
 *       caller names every member, in the order it wants them.
 *
 *   -o uid=N, -o gid=N, -o uname=NAME, -o gname=NAME
 *       Every member header carries these owner fields instead of the
 *       file's own.  An ID given without its name leaves the name field
 *       empty (a reader then takes the ID), so a header never pairs the
 *       replaced ID with the real owner's name.  Keywords are separated by
 *       commas or given by repeating -o; any other keyword is refused.
 *
 * tar runs on the same engine and does not use either option.
 */

#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <grp.h>
#include <inttypes.h>
#include <limits.h>
#include <pwd.h>
#include <regex.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/pax/archive.h"

#define BLOCK_SIZE 512U

/* The largest extension header body this reader accepts. */
#define EXTENSION_MAX 1048576U

/* The block size of a ustar or pax archive written without -b. */
#define DEFAULT_BLOCK_SIZE 10240U

/* The largest block size -b takes: the most a portable application may ask for. */
#define OUTPUT_BLOCK_MAX 32256U

/*
 * The modes of operation, as bits, so that the table of what each option
 * may be used with can name several of them at once.
 */
enum run_mode {
	RUN_MODE_LIST = 1,
	RUN_MODE_READ = 2,
	RUN_MODE_WRITE = 4,
	RUN_MODE_COPY = 8
};

/* How -H and -L follow the symbolic links met while a file hierarchy is archived. */
enum follow_mode {
	FOLLOW_NONE,
	FOLLOW_OPERANDS,
	FOLLOW_ALL
};

struct tar_header {
	char name[100];
	char mode[8];
	char uid[8];
	char gid[8];
	char size[12];
	char mtime[12];
	char checksum[8];
	char type;
	char linkname[100];
	char magic[6];
	char version[2];
	char uname[32];
	char gname[32];
	char devmajor[8];
	char devminor[8];
	char prefix[155];
	char padding[12];
};

/*
 * The owner fields -o replaces in every member header written.
 *
 * One instance is filled while the command line is parsed and read while
 * members are written.  A field with no "have" flag is taken from the file
 * as usual.
 */
struct owner_override {
	int any;		/* some keyword was given */
	int have_uid;
	uint64_t uid;
	int have_gid;
	uint64_t gid;
	int have_uname;
	char uname[32];
	int have_gname;
	char gname[32];
};

struct hard_link {
	dev_t device;
	ino_t inode;
	char *name;
	struct hard_link *next;
};

struct substitution {
	regex_t expression;
	char *replacement;
	int global;
	struct substitution *next;
};

/*
 * What one option of the command line may be used with.
 *
 * The table of these is read once the command line is parsed, so that an
 * option the mode of operation has no use for is refused rather than
 * ignored.
 */
struct option_modes {
	int letter;
	int modes;
};

/*
 * One directory on the path from the operand of a write down to the
 * directory being visited.
 *
 * The chain lives on the stack of the walk, one link per level, and tells
 * a directory that leads back into one of its own ancestors.
 */
struct tree_ancestor {
	dev_t device;
	ino_t inode;
	const struct tree_ancestor *parent;
};

/*
 * A member already in the archive that -u -a appends to: its name and the
 * time it was modified, so that a file is added only when it is newer.
 */
struct archived_time {
	char *name;
	uint64_t modification;
	struct archived_time *next;
};

/*
 * A file a copy with -l may link to instead of copying.
 *
 * The copy writes the source tree as an archive and reads it back into the
 * destination.  One record per regular file names where the member of the
 * archive came from, so that the reading half can link the destination to it.
 */
struct copy_source {
	char *member;
	char *source;
	int through_link;
	struct copy_source *next;
};

/*
 * What the extension headers before a member say about it.
 *
 * A pax extended header (type x) or a GNU long name header (type L or K)
 * describes the ustar header that follows it.  The fields it overrides
 * collect here and are taken by that next member, which empties it again.
 */
struct extension {
	char *path;
	char *linkpath;
	int have_size;
	uint64_t size;
	int have_mtime;
	uint64_t mtime;
	int have_atime;
	uint64_t atime;
};

/*
 * What an extracted member is given besides its contents: its mode, its
 * times and its owner, as the archive holds them.  Which of them it is
 * really given is up to -p.
 */
struct member_metadata {
	mode_t mode;
	time_t modification;
	int have_access;	/* the archive holds an access time (pax atime) */
	time_t access;
	int have_owner;		/* the owner fields could be read */
	uid_t user;
	gid_t group;
};

/*
 * A directory extracted, whose metadata waits for the end of the archive:
 * the members created in it afterwards would change its time, and a mode
 * without write permission would keep them from being created.
 */
struct deferred_directory {
	char *name;
	struct member_metadata metadata;
	struct deferred_directory *next;
};

/*
 * The last name looked up in the user or group database and the ID it
 * gave, so that a tree owned by a few users costs a few lookups.
 */
struct name_cache {
	int valid;
	int found;
	unsigned long id;
	char name[33];
};

/*
 * The archive being written or read: a file, a pipe, or standard input or
 * output.  The command that runs the engine sets it before the first
 * member and closes it after the last.
 */
FILE *archive_file;

/*
 * The exit status so far.  A member that cannot be archived or extracted
 * sets it to 1 and the run goes on with the next one.
 */
int exit_status;

/* Whether each member is named as it is archived or extracted (-v), and where. */
int verbose;
FILE *verbose_stream;

/*
 * What extracted members are given of what the archive holds (pax -p):
 * the mode bits, the modification time, the access time and the owner.
 * A member whose mode bits are not kept gets them from the archive less
 * the umask, as a file the process creates would.
 */
int preserve_mode;
int preserve_time = 1;
int preserve_access_time = 1;
int preserve_owner;

/*
 * Whether the set-user-ID and set-group-ID bits are kept with the mode even
 * when the owner is not: tar keeps them; pax gives them only to a member
 * whose owner it kept (POSIX pax -p).
 */
int keep_set_id;

/* The name the messages start with: pax, or tar when tar runs the engine. */
const char *program_name = "pax";

/* Whether a listing shows each member's type, permissions, owner, size and time (tar -tv). */
int list_long;

/* Whether regular members are written to standard output instead of extracted (tar -O). */
int extract_to_stdout;

/* Whether a pattern that names a directory also selects the members under it (tar). */
int pattern_selects_subtree;

/*
 * How many leading components of each member's name are dropped when it
 * is extracted or listed (tar --strip-components).  A member left with
 * no name is passed over.
 */
unsigned strip_components;

static struct hard_link *links;
static struct substitution *substitutions;

/* The directories whose metadata is applied when the archive has been read. */
static struct deferred_directory *deferred_directories;

/* The umask, which a member whose mode bits are not kept is subject to. */
static mode_t creation_mask;

/*
 * Whether each member written carries its access time in a pax extended
 * header: set while pax -rw copies, so that -p e and -p a can keep it.
 */
static int write_access_times;

/*
 * Whether a directory is archived as its own entry only (-d), so that the
 * caller's list of names decides every member.  It is set while the command
 * line is parsed, stays set for the run, and is zero for tar, which never
 * sets it.
 */
static int write_no_descent;

/*
 * The owner replacement asked for with -o, all zero (no replacement) unless
 * the command line gave a keyword.  It is read for every member written and
 * is never changed after the command line is parsed.
 */
static struct owner_override owner_override;

/* The owners looked up last: by ID when writing, by name when extracting. */
static struct name_cache user_name_cache;
static struct name_cache group_name_cache;
static struct name_cache user_id_cache;
static struct name_cache group_id_cache;

/*
 * The block size the archive written is a whole number of: -b, or the format's own
 * for pax, and 0 (no padding) for tar.  It is set while the command line is
 * parsed and is never changed after.
 */
static size_t output_block_size;

/*
 * How many bytes have been written to archive_file so far.  finish_archive
 * pads the archive to a block of output_block_size by it; an archive
 * appended to starts at the place the new members begin.
 */
static uint64_t archive_bytes_written;

/*
 * Selection by -c: whether the members that no pattern matches are the
 * ones selected.  Set while the command line is parsed.
 */
static int select_inverted;

/*
 * Selection by -n: whether each pattern selects only the first member that
 * matches it.  Set while the command line is parsed.
 */
static int select_first_only;

/*
 * Which patterns -n has used up: one flag per pattern operand, allocated
 * for the archive being read and empty (NULL) the rest of the time.
 */
static unsigned char *pattern_used;

/* Whether each file or member is shown to the user to be renamed (-i). */
static int rename_interactively;

/* The terminal the -i prompts go to and the answers come from, once it is opened. */
static FILE *terminal;

/* Whether a file that already exists is left as it is on extraction (-k). */
static int keep_existing;

/*
 * Whether only files newer than the one of the same name are taken (-u):
 * a member newer than the file it would replace, a file newer than the
 * member already in the archive it is appended to.
 */
static int update_only;

/* Whether the access time of each file read is put back as it was (-t). */
static int restore_access_time;

/* Whether a copy links the files of the destination to the source (-l). */
static int link_on_copy;

/* How symbolic links are followed while a file hierarchy is archived (-H, -L). */
static int follow_links = FOLLOW_NONE;

/* Whether the walk of a file hierarchy stays on the device of its operand (-X). */
static int stay_on_device;

/*
 * Whether the listing of -v is the table POSIX gives for pax: a hard link
 * is shown as a plain file followed by " == " and its target.  tar's
 * listing, which marks the hard link with an h, is the default.
 */
static int list_pax_form;

/*
 * The members already in the archive that -u -a appends to, with their
 * times.  Empty unless -u and -a were both given.
 */
static struct archived_time *archived_times;

/*
 * The regular files a copy with -l may link to, kept while the copy runs,
 * and the directory the copy was started in, which their names are relative
 * to.  The directory is -1 outside a copy.
 */
static struct copy_source *copy_sources;
static int copy_source_directory = -1;

static int add_substitution(const char *argument);
static int parse_block_size(const char *argument, size_t *size);
static int check_option_modes(const unsigned char *given, int mode);
static int walk_tree(const char *filesystem_name, const char *stored_name, const struct tree_ancestor *ancestors, int operand, dev_t root_device);
static int crosses_device(dev_t root_device, const struct stat *status);
static int is_own_ancestor(const struct tree_ancestor *ancestors, const struct stat *status);
static char *interactive_name(const char *name);
static int path_exists(const char *path);
static int member_is_newer(const char *name, uint64_t modification);
static int select_member(const char *name, char **patterns, int pattern_count);
static int load_archived_times(void);
static int file_is_newer_than_archived(const char *name, uint64_t modification);
static void restore_file_access_time(FILE *input, const struct stat *status);
static int remember_copy_source(const char *member, const char *source, int through_link);
static int link_copy_source(const char *member);
static void forget_copy_sources(void);
static void usage(void);
static int parse_owner_keywords(const char *argument);
static int parse_owner_id(const char *value, uint64_t *id);
static int parse_owner_name(const char *value, size_t length, char *field, size_t field_size);
static int copy_operands(char **operands, int count, const char *destination);
static int write_operands(char **operands, int count);
static void write_standard_input_names(void);
static int write_member(const char *filesystem_name, const char *stored_name, const struct stat *status);
static const char *known_link(const struct stat *status);
static int fill_header(struct tar_header *header, const char *name, const struct stat *status, char type, const char *linkname, off_t size);
static int split_header_name(struct tar_header *header, const char *name);
static int format_octal(char *field, size_t length, uint64_t value);
static unsigned header_checksum(const struct tar_header *header);
static int write_all(FILE *file, const void *buffer, size_t length);
static int copy_stream(FILE *input, FILE *output, uint64_t length);
static int read_all(FILE *file, void *buffer, size_t length);
static int pad_output(uint64_t length);
static int remember_link(const struct stat *status, const char *name);
static int parse_preserve(const char *string);
static int write_access_header(const struct stat *status);
static void fill_owner_names(struct tar_header *header, const struct stat *status);
static void fill_file_owner_name(struct tar_header *header, const struct stat *status);
static void fill_file_group_name(struct tar_header *header, const struct stat *status);
static int read_members(int extract, char **patterns, int pattern_count);
static void read_metadata(const struct tar_header *header, uint64_t mode, uint64_t mtime, struct member_metadata *metadata);
static int extract_member(char type, const char *name, const char *linkname, uint64_t size, const struct member_metadata *metadata);
static void extract_directory(const char *name, const struct member_metadata *metadata);
static void defer_directory(const char *name, const struct member_metadata *metadata);
static void apply_deferred_directories(void);
static void extract_link(const char *name, const char *linkname, int symbolic, const struct member_metadata *metadata);
static void extract_fifo(const char *name, const struct member_metadata *metadata);
static int read_extension(char type, uint64_t size, struct extension *extension);
static int parse_extension_records(const char *records, size_t length, struct extension *extension);
static int apply_extension_record(const char *key, size_t key_length, const char *value, size_t value_length, struct extension *extension);
static int key_is(const char *key, size_t key_length, const char *word);
static int parse_decimal(const char *text, size_t length, uint64_t *value);
static int take_extension(struct extension *extension, const struct tar_header *header, char **raw_name, char **linkname, uint64_t *size, uint64_t *mtime, uint64_t *atime);
static char *header_linkname(const struct tar_header *header);
static void clear_extension(struct extension *extension);
static int zero_block(const unsigned char *block);
static int parse_octal(const char *field, size_t length, uint64_t *value);
static char *archive_name(const struct tar_header *header);
static char *transform_name(const char *name);
static char *replace_once(const char *input, const struct substitution *rule, int *matched);
static int pattern_selects(const char *pattern, const char *name);
static int skip_payload(uint64_t length);
static int safe_path(const char *path);
static int extract_regular(const char *path, uint64_t size, const struct member_metadata *metadata);
static int make_parents(const char *path);
static int remove_existing(const char *path, int directory);
static void apply_metadata(const char *path, const struct member_metadata *metadata, int symlink);
static int lookup_user(const char *name, size_t length, uid_t *user);
static int lookup_group(const char *name, size_t length, gid_t *group);
static int consume_padding(uint64_t size);
static char *strip_name(char *name);
static void list_member(const struct tar_header *header, const char *name, const char *linkname, uint64_t size, uint64_t mode, uint64_t mtime);
static int copy_member_to_output(const char *name, uint64_t size);

/*
 * Runs the pax command.
 */
int
main(
	int argc,
	char **argv)
{
	int function_result;
	int read_mode;
	int write_mode;
	int append_mode;
	int option;
	const char *archive_name_value;
	const char *format;
	const char *open_mode;
	const char *slash;
	const char *invoked_name;
	int invoked_as_tar;
	int tar_status;
	int error;
	int mode;
	int rejected;
	off_t append_position;
	unsigned char given_options[256];

	/* The engine writes the names of -v to standard error unless the command says otherwise. */
	verbose_stream = stderr;

	/* Run by the name tar, the program takes tar's command line instead of pax's. */
	slash = strrchr(argv[0], '/');
	invoked_name = argv[0];
	if (slash != NULL)
		invoked_name = slash + 1;
	invoked_as_tar = strcmp(invoked_name, "tar") == 0;
	if (invoked_as_tar) {
		tar_status = tar_main(argc, argv);
		return tar_status;
	}

	read_mode = 0;
	write_mode = 0;
	append_mode = 0;
	archive_name_value = NULL;
	format = "ustar";

	/*
	 * pax keeps neither the mode bits nor the owner unless -p asks, and
	 * then the set-ID bits only with the owner; the times are kept.
	 */
	preserve_mode = 0;
	preserve_time = 1;
	preserve_access_time = 1;
	preserve_owner = 0;
	keep_set_id = 0;

	/* No option has been given yet; the table of modes is checked against these. */
	memset(given_options, 0, sizeof(given_options));

	/* Parse each command-line option. */
	while ((option = getopt(argc, argv, "ab:cdf:HiklLno:p:rs:tuvwx:X")) != -1) {
		/* Remembers the option, whatever it means, for the check of the mode. */
		given_options[(unsigned char)option] = 1;

		/* Dispatch the selected command-line option. */
		switch (option) {
		case 'b':
			/* Takes the size the output is a multiple of. */
			error = parse_block_size(optarg, &output_block_size);
			if (error != 0) {
				fprintf(stderr, "pax: invalid block size: %s\n", optarg);
				return 2;
			}

			break;
		case 'c':
			select_inverted = 1;
			break;
		case 'n':
			select_first_only = 1;
			break;
		case 'i':
			rename_interactively = 1;
			break;
		case 'k':
			keep_existing = 1;
			break;
		case 'u':
			update_only = 1;
			break;
		case 't':
			restore_access_time = 1;
			break;
		case 'l':
			link_on_copy = 1;
			break;
		case 'H':
			/* The later of -H and -L decides. */
			follow_links = FOLLOW_OPERANDS;
			break;
		case 'L':
			follow_links = FOLLOW_ALL;
			break;
		case 'X':
			stay_on_device = 1;
			break;
		case 'r':
			read_mode = 1;
			break;
		case 'w':
			write_mode = 1;
			break;
		case 'a':
			append_mode = 1;
			break;
		case 'f':
			archive_name_value = optarg;
			break;
		case 'x':
			format = optarg;
			break;
		case 's':
			/* Handles a failed add substitution operation. */
			if (add_substitution(optarg) != 0) {
				fprintf(stderr,
					"pax: invalid replacement: %s\n",
					optarg);

				/* Reports operation failure. */
				return 2;
			}
			break;
		case 'v':
			verbose = 1;
			break;
		case 'd':
			/* Archives a directory as its own entry only. */
			write_no_descent = 1;
			break;
		case 'o':
			/* Takes the owner fields to write in place of the files' own. */
			error = parse_owner_keywords(optarg);
			if (error != 0) {
				fprintf(stderr, "pax: invalid -o option: %s\n", optarg);
				usage();
				return 2;
			}

			/* Every keyword was taken. */
			break;
		case 'p':
			/* Takes the characteristics to keep or to drop. */
			error = parse_preserve(optarg);
			if (error != 0) {
				fprintf(stderr, "pax: invalid -p string: %s\n", optarg);
				usage();
				return 2;
			}

			/* Every letter was taken. */
			break;
		default:
			usage();

			/* Reports operation failure. */
			return 2;
		}
	}

	/* Names the mode of operation the options select. */
	mode = RUN_MODE_LIST;
	if (read_mode && write_mode)
		mode = RUN_MODE_COPY;
	else if (read_mode)
		mode = RUN_MODE_READ;
	else if (write_mode)
		mode = RUN_MODE_WRITE;

	/* Refuses an option the mode of operation has no use for. */
	rejected = check_option_modes(given_options, mode);
	if (rejected != 0) {
		fprintf(stderr, "pax: -%c cannot be used in this mode\n", rejected);
		usage();
		return 2;
	}

	/*
	 * An archive written without -b is blocked as the format says: ustar and
	 * pax archives at 10240 bytes.  A copy reads its archive straight back and
	 * is not blocked.  tar does not come this way and keeps its own output.
	 */
	if (mode == RUN_MODE_WRITE && output_block_size == 0)
		output_block_size = DEFAULT_BLOCK_SIZE;

	/* -c selects what the patterns do not, -n only the first of what they do: not both. */
	if (select_inverted && select_first_only) {
		fprintf(stderr, "pax: -c and -n cannot be used together\n");
		usage();
		return 2;
	}

	/* The listing of -v in list mode is the table POSIX gives for pax. */
	if (mode == RUN_MODE_LIST && verbose) {
		list_long = 1;
		list_pax_form = 1;
	}

	/* Handles the append mode condition. */
	if (append_mode && !write_mode) {
		fprintf(stderr, "pax: -a requires -w\n");

		/* Reports operation failure. */
		return 2;
	}

	/* -d concerns the files a write or a copy visits, so it needs -w. */
	if (write_no_descent && !write_mode) {
		fprintf(stderr, "pax: -d requires -w\n");
		usage();
		return 2;
	}

	/* -o replaces the owner in the headers a plain write makes, not those of a copy. */
	if (owner_override.any && !write_mode) {
		fprintf(stderr, "pax: -o requires -w\n");
		usage();
		return 2;
	}
	if (owner_override.any && read_mode) {
		fprintf(stderr, "pax: -o cannot be used with -r\n");
		usage();
		return 2;
	}

	/* Handles the read mode condition. */
	if (read_mode && write_mode) {
		/* Validates the command-line arguments. */
		if (archive_name_value != NULL || append_mode ||
		    optind >= argc) {
			usage();

			/* Reports operation failure. */
			return 2;
		}

		/* Computes the function result. */
		function_result = copy_operands(argv + optind, argc - optind - 1,
				     argv[argc - 1]) == 0
			   ? exit_status
			   : 1;

		/* Returns the computed result. */
		return function_result;
	}

	/* Selects the matching value. */
	if (strcmp(format, "ustar") != 0 && strcmp(format, "pax") != 0) {
		fprintf(stderr, "pax: unsupported archive format: %s\n",
			format);

		/* Reports operation failure. */
		return 2;
	}

	/* Handles the write mode condition. */
	if (write_mode) {
		/* Handles the archive name value availability. */
		if (archive_name_value == NULL ||
		    !strcmp(archive_name_value, "-")) {
			/* Handles the append mode condition. */
			if (append_mode) {
				fprintf(
				    stderr,
				    "pax: cannot append to standard output\n");

				/* Reports operation failure. */
				return 2;
			}
			archive_file = stdout;
		} else {
			open_mode = append_mode ? "r+b" : "wb";
			archive_file = fopen(archive_name_value, open_mode);

			/* Handles the archive file availability. */
			if (archive_file == NULL) {
				warn_path("open archive", archive_name_value);

				/* Reports operation failure. */
				return 1;
			}

			/*
			 * With -u the members already in the archive are read first, so that
			 * a file is added only when it is newer than the member of its name.
			 */
			if (append_mode && update_only) {
				error = load_archived_times();
				if (error == 0)
					error = fseeko(archive_file, 0, SEEK_SET);

				/* An archive that cannot be read to its end blocks cannot be appended to. */
				if (error != 0) {
					fprintf(stderr,
						"pax: invalid archive for append: %s\n",
						archive_name_value);
					fclose(archive_file);
					return 1;
				}
			}

			/* Handles a failed position for append operation. */
			if (append_mode &&
			    position_for_append(archive_file) != 0) {
				fprintf(stderr,
					"pax: invalid archive for append: %s\n",
					archive_name_value);
				fclose(archive_file);

				/* Reports operation failure. */
				return 1;
			}

			/* The new members begin where the old ones end, which the padding of -b counts from. */
			if (append_mode) {
				append_position = ftello(archive_file);
				if (append_position >= 0)
					archive_bytes_written = (uint64_t)append_position;
			}
		}

		/* Validates the command-line arguments. */
		if (write_operands(argv + optind, argc - optind) != 0)
			exit_status = 1;

		/* Handles a failed fclose operation. */
		if (archive_file != stdout && fclose(archive_file) != 0)
			exit_status = 1;

		/* Returns the computed result. */
		return exit_status;
	}

	/* Handles the archive name value availability. */
	if (archive_name_value == NULL || !strcmp(archive_name_value, "-")) {
		archive_file = stdin;
	} else {
		archive_file = fopen(archive_name_value, "rb");

		/* Handles the archive file availability. */
		if (archive_file == NULL) {
			warn_path("open archive", archive_name_value);

			/* Reports operation failure. */
			return 1;
		}
	}

	/* Validates the command-line arguments. */
	if (read_archive(read_mode, argv + optind, argc - optind) != 0) {
		fprintf(stderr, "pax: archive read failed\n");
		exit_status = 1;
	}

	/* Handles a failed fclose operation. */
	if (archive_file != stdin && fclose(archive_file) != 0)
		exit_status = 1;

	/* Returns the computed result. */
	return exit_status;
}

/* Supports the add substitution operation. */
static int
add_substitution(
	const char *argument)
{
	char delimiter;
	const char *expression_end;
	const char *replacement_end;
	char *expression;
	struct substitution *rule;

	/* Handles the argument condition. */
	if (argument[0] == '\0')
		return -1;
	delimiter = argument[0];
	expression_end = strchr(argument + 1, delimiter);

	/* Handles the expression end availability. */
	if (expression_end == NULL)
		return -1;
	replacement_end = strchr(expression_end + 1, delimiter);

	/* Handles the replacement end availability. */
	if (replacement_end == NULL)
		return -1;
	expression =
	    strndup(argument + 1, (size_t)(expression_end - argument - 1));
	rule = calloc(1, sizeof(*rule));

	/* Handles the expression availability. */
	if (expression == NULL || rule == NULL) {
		free(expression);
		free(rule);

		/* Reports operation failure. */
		return -1;
	}
	rule->replacement = strndup(
	    expression_end + 1, (size_t)(replacement_end - expression_end - 1));

	/* Handles a failed regcomp operation. */
	if (rule->replacement == NULL ||
	    regcomp(&rule->expression, expression, 0) != 0) {
		free(expression);
		free(rule->replacement);
		free(rule);

		/* Reports operation failure. */
		return -1;
	}
	free(expression);

	/* Process each element required by the operation. */
	for (replacement_end++; *replacement_end != '\0'; replacement_end++) {
		/* Handles the replacement end condition. */
		if (*replacement_end == 'g')
			rule->global = 1;
		else if (*replacement_end != 'p') {
			regfree(&rule->expression);
			free(rule->replacement);
			free(rule);

			/* Reports operation failure. */
			return -1;
		}
	}
	rule->next = substitutions;
	substitutions = rule;

	/* Reports successful completion. */
	return 0;
}

/* Supports the usage operation. */
static void
usage(
	void)
{
	fprintf(stderr,
		"usage: pax [-cdnv] [-H|-L] [-f archive] [-s replacement] [pattern ...]\n"
		"       pax -r [-c|-n] [-dikuv] [-H|-L] [-f archive] [-p string] [-s replacement] [pattern ...]\n"
		"       pax -w [-adituvX] [-H|-L] [-b blocksize] [-f archive] [-x ustar] [-o keyword=value[,...]] [file ...]\n"
		"           keywords: uid=N gid=N uname=NAME gname=NAME\n"
		"       pax -rw [-dikltuvX] [-H|-L] [-p string] [-s replacement] [file ...] directory\n");
}

/*
 * Takes the argument of -b: a decimal number of bytes that is a multiple
 * of 512 and no more than 32256.  Returns 0 and the size, or -1 for any
 * other text.
 */
static int
parse_block_size(
	const char *argument,
	size_t *size)
{
	uint64_t value;
	uint64_t remainder;
	int digit;

	/* A number starts with a digit. */
	if (*argument < '0' || *argument > '9')
		return -1;

	/* Reads the digits, refusing a value past the largest block. */
	value = 0;
	while (*argument >= '0' && *argument <= '9') {
		digit = *argument - '0';
		value = value * 10 + (uint64_t)digit;
		if (value > OUTPUT_BLOCK_MAX)
			return -1;

		/* Moves on to the next digit. */
		argument++;
	}

	/* Anything after the digits is not a number of bytes. */
	if (*argument != '\0')
		return -1;

	/* A block holds whole 512-byte records of the archive. */
	remainder = value % BLOCK_SIZE;
	if (value == 0 || remainder != 0)
		return -1;

	/* Hands the size to the caller. */
	*size = (size_t)value;

	/* Succeeded: the size is one the archive can be blocked at. */
	return 0;
}

/*
 * Looks for an option that was given and that the mode of operation does
 * not allow, by the table of what each option may be used with.  Returns
 * the letter of the first one found, or 0 when every option fits the mode.
 */
static int
check_option_modes(
	const unsigned char *given,
	int mode)
{
	/*
	 * The modes each option the selection and the walk added may be used in,
	 * which are the forms of the synopsis the option appears in.  The older
	 * options are not listed: they keep the checks they have always had.
	 */
	static const struct option_modes option_mode_table[] = {
		{ 'b', RUN_MODE_WRITE },
		{ 'c', RUN_MODE_LIST | RUN_MODE_READ },
		{ 'i', RUN_MODE_READ | RUN_MODE_WRITE | RUN_MODE_COPY },
		{ 'k', RUN_MODE_READ | RUN_MODE_COPY },
		{ 'l', RUN_MODE_COPY },
		{ 'n', RUN_MODE_LIST | RUN_MODE_READ },
		{ 't', RUN_MODE_WRITE | RUN_MODE_COPY },
		{ 'u', RUN_MODE_READ | RUN_MODE_WRITE | RUN_MODE_COPY },
		{ 'X', RUN_MODE_WRITE | RUN_MODE_COPY },
		{ 0, 0 }
	};
	int index;

	/* Looks at each option of the table in turn. */
	for (index = 0; option_mode_table[index].letter != 0; index++) {
		/* An option not given has nothing to check. */
		if (!given[option_mode_table[index].letter])
			continue;

		/* An option given in a mode its synopsis does not name is refused. */
		if ((option_mode_table[index].modes & mode) == 0)
			return option_mode_table[index].letter;
	}

	/* Succeeded: every option given fits the mode. */
	return 0;
}

/*
 * Takes the argument of one -o: owner keywords separated by commas, each
 * keyword=value.  uid and gid take a number that fits the ustar field, and
 * uname and gname a name that fits it with its terminator; any other
 * keyword is refused, and so is a value that does not fit.  Returns 0 when
 * every keyword was taken, else -1 and nothing of a refused keyword is kept.
 */
static int
parse_owner_keywords(
	const char *argument)
{
	const char *start;
	const char *end;
	const char *comma;
	const char *equals;
	const char *value;
	size_t key_length;
	size_t value_length;
	uint64_t id;
	int error;

	/* Takes each comma-separated keyword in turn. */
	start = argument;
	for (;;) {
		comma = strchr(start, ',');
		end = start + strlen(start);
		if (comma != NULL)
			end = comma;

		/* A keyword is name=value; a bare word or an empty keyword is not one. */
		equals = memchr(start, '=', (size_t)(end - start));
		if (equals == NULL)
			return -1;
		key_length = (size_t)(equals - start);
		value = equals + 1;
		value_length = (size_t)(end - value);
		if (value_length == 0)
			return -1;

		/* Stores the value under the keyword it names. */
		if (key_length == 3 && memcmp(start, "uid", 3) == 0) {
			error = parse_owner_id(value, &id);
			if (error != 0)
				return -1;
			owner_override.uid = id;
			owner_override.have_uid = 1;
		} else if (key_length == 3 && memcmp(start, "gid", 3) == 0) {
			error = parse_owner_id(value, &id);
			if (error != 0)
				return -1;
			owner_override.gid = id;
			owner_override.have_gid = 1;
		} else if (key_length == 5 && memcmp(start, "uname", 5) == 0) {
			error = parse_owner_name(value, value_length, owner_override.uname, sizeof(owner_override.uname));
			if (error != 0)
				return -1;
			owner_override.have_uname = 1;
		} else if (key_length == 5 && memcmp(start, "gname", 5) == 0) {
			error = parse_owner_name(value, value_length, owner_override.gname, sizeof(owner_override.gname));
			if (error != 0)
				return -1;
			owner_override.have_gname = 1;
		} else {
			/* No other keyword is supported. */
			return -1;
		}
		owner_override.any = 1;

		/* The last keyword ends the argument. */
		if (comma == NULL)
			break;
		start = comma + 1;
	}

	/* Succeeded: every keyword was taken. */
	return 0;
}

/*
 * Reads a decimal owner ID.  It must be digits only and fit the seven octal
 * digits of a ustar uid or gid field (at most 2097151).  Returns 0 and the
 * ID, or -1.  The text ends at the end of the string or at a comma.
 */
static int
parse_owner_id(
	const char *value,
	uint64_t *id)
{
	uint64_t result;
	int digit;

	/* Accumulates the digits, refusing a value that no longer fits. */
	result = 0;
	if (*value < '0' || *value > '9')
		return -1;
	while (*value >= '0' && *value <= '9') {
		digit = *value - '0';
		result = result * 10 + (uint64_t)digit;
		if (result > 2097151U)
			return -1;
		value++;
	}

	/* Anything left that is not the end of the keyword is not a number. */
	if (*value != '\0' && *value != ',')
		return -1;
	*id = result;

	/* Succeeded: the ID fits its header field. */
	return 0;
}

/*
 * Copies an owner name into its field of the replacement.  It must fit the
 * ustar uname or gname field with its terminator (31 characters).  Returns 0,
 * or -1 for a name that is too long.
 */
static int
parse_owner_name(
	const char *value,
	size_t length,
	char *field,
	size_t field_size)
{
	/* A name as long as the field would lose its terminator. */
	if (length >= field_size)
		return -1;
	memset(field, 0, field_size);
	memcpy(field, value, length);

	/* Succeeded: the name fits its header field. */
	return 0;
}

/*
 * Takes a -p string: each letter keeps (e, o, p) or drops (a, m) a
 * characteristic of the extracted files, the later letter winning where
 * two disagree (POSIX pax).  Returns -1 for a letter it does not know.
 */
static int
parse_preserve(
	const char *string)
{
	const char *letter;

	/* Each letter, in order. */
	for (letter = string; *letter != '\0'; letter++) {
		/* What the letter keeps or drops. */
		switch (*letter) {
		case 'a':
			preserve_access_time = 0;
			break;
		case 'e':
			preserve_owner = 1;
			preserve_mode = 1;
			preserve_access_time = 1;
			preserve_time = 1;
			break;
		case 'm':
			preserve_time = 0;
			break;
		case 'o':
			preserve_owner = 1;
			break;
		case 'p':
			preserve_mode = 1;
			break;
		default:
			return -1;
		}
	}

	/* Succeeded: every letter was known. */
	return 0;
}

/* Supports the copy operands operation. */
static int
copy_operands(
	char **operands,
	int count,
	const char *destination)
{
	FILE *temporary;
	int saved_directory;
	int error;
	struct stat status;

	/* Handles a failed stat operation. */
	if (stat(destination, &status) != 0 || !S_ISDIR(status.st_mode)) {
		fprintf(stderr,
			"pax: copy destination is not a directory: %s\n",
			destination);

		/* Reports operation failure. */
		return -1;
	}
	temporary = tmpfile();

	/* Handles the temporary availability. */
	if (temporary == NULL)
		return -1;
	archive_file = temporary;

	/*
	 * The copy is a pax archive read back at once, so it carries the
	 * access times the ustar header has no field for.
	 */
	write_access_times = 1;
	error = write_operands(operands, count);
	write_access_times = 0;

	/*
	 * The names were put to the user while the files were written; the
	 * archive read back is not put to them a second time.
	 */
	rename_interactively = 0;

	/* The archive is read back from its start. */
	if (error == 0)
		error = fseeko(temporary, 0, SEEK_SET);
	if (error != 0) {
		fclose(temporary);
		return -1;
	}
	saved_directory = open(".", O_RDONLY | O_DIRECTORY);

	/* Handles a failed chdir operation. */
	if (saved_directory < 0 || chdir(destination) != 0) {
		/* Handles the saved directory condition. */
		if (saved_directory >= 0)
			close(saved_directory);
		fclose(temporary);

		/* Reports operation failure. */
		return -1;
	}

	/*
	 * Reads the archive into the destination.  With -l a file is linked to
	 * its source, which is found from the directory the copy began in.
	 */
	copy_source_directory = saved_directory;
	(void)read_archive(1, NULL, 0);
	copy_source_directory = -1;
	forget_copy_sources();

	/* Handles a failed fchdir operation. */
	if (fchdir(saved_directory) != 0) {
		fprintf(stderr, "pax: cannot return to original directory\n");
		exit_status = 1;
	}
	close(saved_directory);
	fclose(temporary);

	/* Returns the computed result. */
	return exit_status ? -1 : 0;
}

/* Supports the write operands operation. */
static int
write_operands(
	char **operands,
	int count)
{
	int function_result;
	const char *stored;
	int index;

	/* Process each remaining element. */
	for (index = 0; index < count; index++) {
		stored = portable_name(operands[index]);

		/* Handles a failed write tree operation. */
		if (write_tree(operands[index], stored) != 0)
			exit_status = 1;
	}

	/* With no file operand, the names come from standard input (POSIX). */
	if (count == 0)
		write_standard_input_names();

	/* Obtains the finish archive result. */
	function_result = finish_archive();

	/* Returns the computed result. */
	return function_result;
}

/*
 * Reports the name a path is stored under in an archive.
 *
 * The leading slashes and ./ parts are dropped, so the archive extracts
 * relative to wherever it is read; a path of only those is ".".
 */
const char *
portable_name(
	const char *name)
{
	/* Continue while the operation condition remains true. */
	while (name[0] == '/' || (name[0] == '.' && name[1] == '/'))
		name += name[0] == '/' ? 1 : 2;

	/* Returns the computed result. */
	return *name == '\0' ? "." : name;
}

/*
 * Archives each file named on a line of standard input, as a file operand
 * would be: a directory brings the files under it.  An empty line names
 * nothing.
 */
static void
write_standard_input_names(
	void)
{
	char *line;
	size_t capacity;
	ssize_t length;

	line = NULL;
	capacity = 0;

	/* Archives the file named on each line. */
	while ((length = getline(&line, &capacity, stdin)) != -1) {
		/* Drops the line's newline. */
		if (length > 0 && line[length - 1] == '\n')
			line[--length] = '\0';

		/* Skips a line that names nothing. */
		if (length == 0)
			continue;

		/* Handles a failed write tree operation. */
		if (write_tree(line, portable_name(line)) != 0)
			exit_status = 1;
	}

	/* Handles a failed read of the names. */
	if (ferror(stdin)) {
		fprintf(stderr, "pax: cannot read file names: %s\n",
			strerror(errno));
		exit_status = 1;
	}
	free(line);
}

/*
 * Archives a file under a stored name, and every file under it when it
 * is a directory.
 */
int
write_tree(
	const char *filesystem_name,
	const char *stored_name)
{
	int error;

	/* Walks the operand as the root of its file hierarchy. */
	error = walk_tree(filesystem_name, stored_name, NULL, 1, 0);

	/* Reports whether the operand could be archived. */
	return error;
}

/*
 * Archives one file of a file hierarchy, and the files under it when it is
 * a directory.
 *
 * The operand is the file the walk began at, and root_device is the device
 * it is on, which -X keeps the walk to.  The ancestors are the directories
 * above this one on the path from the operand.
 */
static int
walk_tree(
	const char *filesystem_name,
	const char *stored_name,
	const struct tree_ancestor *ancestors,
	int operand,
	dev_t root_device)
{
	char *child_fs;
	char *child_stored;
	char *renamed;
	const char *member_name;
	size_t fs_length;
	size_t stored_length;
	struct stat status;
	struct stat target;
	struct tree_ancestor here;
	DIR *directory;
	struct dirent *entry;
	int follow;
	int through_link;
	int is_link;
	int is_directory;
	int is_regular;
	int looped;
	int crossed;
	int written;
	int newer;
	int error;

	/* Reads the file's own status, the link itself when it is one. */
	error = lstat(filesystem_name, &status);
	if (error != 0) {
		warn_path("stat", filesystem_name);
		return -1;
	}

	/*
	 * A symbolic link is followed when -L says every one is, or -H says so
	 * and it is named on the command line.  A link to nothing is archived
	 * as the link, since there is no file to take the place of it.
	 */
	follow = 0;
	if (follow_links == FOLLOW_ALL)
		follow = 1;
	else if (follow_links == FOLLOW_OPERANDS && operand)
		follow = 1;

	/* Only a link has a file to follow to. */
	is_link = S_ISLNK(status.st_mode);
	through_link = 0;
	if (follow && is_link) {
		error = stat(filesystem_name, &target);
		if (error == 0) {
			status = target;
			through_link = 1;
		}
	}

	/* The device the walk keeps to is that of the file it began at. */
	if (operand)
		root_device = status.st_dev;

	/* A directory that leads back into one above it would be walked for ever. */
	is_directory = S_ISDIR(status.st_mode);
	if (is_directory) {
		looped = is_own_ancestor(ancestors, &status);
		if (looped) {
			fprintf(stderr, "%s: %s: directory loop\n", program_name, filesystem_name);
			exit_status = 1;
			return -1;
		}
	}

	/*
	 * Chooses the name the member is written under.  A file that is not
	 * newer than the member the archive has of its name is left out with
	 * -u, and the user may rename it or leave it out with -i.
	 */
	member_name = stored_name;
	renamed = NULL;
	newer = 1;
	if (update_only)
		newer = file_is_newer_than_archived(stored_name, (uint64_t)status.st_mtime);

	/* With -i the user may rename the member or leave it out. */
	if (newer && rename_interactively) {
		renamed = interactive_name(stored_name);
		if (renamed == NULL)
			newer = 0;
		else
			member_name = renamed;
	}

	/* Writes the member. */
	written = -1;
	if (newer)
		written = write_member(filesystem_name, member_name, &status);

	/* Notes where a copy with -l may link the member's file from. */
	is_regular = S_ISREG(status.st_mode);
	if (written == 0 && link_on_copy && is_regular)
		(void)remember_copy_source(member_name, filesystem_name, through_link);

	/* The name the user gave is not needed once the member is written. */
	free(renamed);

	/* Only a directory has files under it. */
	if (!is_directory)
		return 0;

	/* With -d the directory is the whole entry and nothing under it is visited. */
	if (write_no_descent)
		return 0;

	/* With -X a directory on another device is archived but not entered. */
	if (stay_on_device) {
		crossed = crosses_device(root_device, &status);
		if (crossed)
			return 0;
	}

	/* Opens the directory to visit what is in it. */
	directory = opendir(filesystem_name);

	/* Handles the directory availability. */
	if (directory == NULL) {
		warn_path("open directory", filesystem_name);

		/* Reports operation failure. */
		return -1;
	}

	/* This directory is an ancestor of everything the walk meets under it. */
	here.device = status.st_dev;
	here.inode = status.st_ino;
	here.parent = ancestors;
	while ((entry = readdir(directory)) != NULL) {
		/* Selects the matching value. */
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		fs_length = strlen(filesystem_name) + strlen(entry->d_name) + 2;
		stored_length = strlen(stored_name) + strlen(entry->d_name) + 2;
		child_fs = malloc(fs_length);
		child_stored = malloc(stored_length);

		/* Handles the child fs availability. */
		if (child_fs == NULL || child_stored == NULL) {
			free(child_fs);
			free(child_stored);
			exit_status = 1;
			break;
		}
		(void)snprintf(child_fs, fs_length, "%s/%s", filesystem_name,
			       entry->d_name);
		(void)snprintf(child_stored, stored_length, "%s/%s",
			       stored_name, entry->d_name);
		(void)walk_tree(child_fs, child_stored, &here, 0, root_device);
		free(child_fs);
		free(child_stored);
	}

	/* Handles a failed closedir operation. */
	if (closedir(directory) != 0)
		warn_path("close directory", filesystem_name);

	/* Reports successful completion. */
	return 0;
}

/*
 * Tells whether a directory is on another device than the file the walk
 * began at, which -X does not enter.  Returns 1 when it is, else 0.
 */
static int
crosses_device(
	dev_t root_device,
	const struct stat *status)
{
	/* A directory on the device of the operand is part of its hierarchy. */
	if (status->st_dev == root_device)
		return 0;

	/* Succeeded: the directory is on another device. */
	return 1;
}

/*
 * Tells whether a directory is one of the directories the walk is already
 * inside, so that entering it would not end.  Returns 1 when it is, else 0.
 */
static int
is_own_ancestor(
	const struct tree_ancestor *ancestors,
	const struct stat *status)
{
	const struct tree_ancestor *ancestor;
	int same_device;
	int same_inode;

	/* Compares the directory with each one above it. */
	for (ancestor = ancestors;
	     ancestor != NULL;
	     ancestor = ancestor->parent) {
		/* The same device and i-node name the same directory. */
		same_device = ancestor->device == status->st_dev;
		same_inode = ancestor->inode == status->st_ino;
		if (same_device && same_inode)
			return 1;
	}

	/* Succeeded: the directory is not one of its own ancestors. */
	return 0;
}

/*
 * Asks the user, at the terminal, what to call a file or member of a name.
 * A blank line leaves it out and a single period keeps the name.  Returns
 * the name to use in memory the caller frees, or NULL when it is left out.
 * A terminal that cannot be opened or that has no more input ends the
 * command with a failure, as -i requires.
 */
static char *
interactive_name(
	const char *name)
{
	char *line;
	char *answer;
	size_t capacity;
	ssize_t length;
	int different;

	/* Opens the terminal the first time a name has to be asked for. */
	if (terminal == NULL) {
		terminal = fopen("/dev/tty", "r+");
		if (terminal == NULL) {
			fprintf(stderr, "%s: cannot open /dev/tty: %s\n",
				program_name, strerror(errno));
			exit(1);
		}
	}

	/* Puts the name to the user and reads the line that answers it. */
	fprintf(terminal, "%s: ", name);
	fflush(terminal);
	line = NULL;
	capacity = 0;
	length = getline(&line, &capacity, terminal);
	if (length < 0) {
		fprintf(stderr, "%s: end of input on /dev/tty\n", program_name);
		free(line);
		exit(1);
	}

	/* Drops the newline that ended the answer. */
	if (length > 0 && line[length - 1] == '\n')
		line[--length] = '\0';

	/* A blank answer leaves the file out. */
	if (length == 0) {
		free(line);
		return NULL;
	}

	/* A period keeps the name as it was. */
	different = strcmp(line, ".");
	if (different == 0) {
		free(line);
		answer = strdup(name);
		if (answer == NULL) {
			exit_status = 1;
			return NULL;
		}

		/* Succeeded: the name is kept. */
		return answer;
	}

	/* Succeeded: the line is the new name. */
	return line;
}

/*
 * Reports an operation on a path that failed, with errno's reason, and
 * records the failure in the exit status.
 */
void
warn_path(
	const char *operation,
	const char *path)
{
	fprintf(stderr, "%s: %s %s: %s\n", program_name, operation, path, strerror(errno));
	exit_status = 1;
}

/* Supports the write member operation. */
static int
write_member(
	const char *filesystem_name,
	const char *stored_name,
	const struct stat *status)
{
	ssize_t count;
	struct tar_header header;
	char linkname[PATH_MAX + 1];
	const char *hardlink;
	char type;
	off_t size;
	FILE *input;
	int error;

	hardlink = NULL;
	size = 0;
	input = NULL;

	/* Handles a failed S ISREG operation. */
	if (S_ISREG(status->st_mode)) {
		/* Checks the operation status. */
		if (status->st_nlink > 1)
			hardlink = known_link(status);
		type = hardlink == NULL ? '0' : '1';
		size = hardlink == NULL ? status->st_size : 0;
	} else if (S_ISDIR(status->st_mode))
		type = '5';
	else if (S_ISLNK(status->st_mode)) {
		count = readlink(filesystem_name, linkname, PATH_MAX);

		/* Checks the remaining item count. */
		if (count < 0) {
			warn_path("readlink", filesystem_name);

			/* Reports operation failure. */
			return -1;
		}
		linkname[count] = '\0';
		type = '2';
	} else if (S_ISFIFO(status->st_mode)) {
		type = '6';
	} else {
		fprintf(stderr, "%s: unsupported file type: %s\n",
			program_name, filesystem_name);
		exit_status = 1;

		/* Reports operation failure. */
		return -1;
	}

	/* While copying, a pax extended header carries the access time first. */
	if (write_access_times) {
		error = write_access_header(status);
		if (error != 0) {
			warn_path("write archive member", stored_name);
			return -1;
		}
	}

	/* Handles a failed fill header operation. */
	if (fill_header(&header, stored_name, status, type,
			type == '1'   ? hardlink
			: type == '2' ? linkname
				      : NULL,
			size) != 0) {
		warn_path("archive name", stored_name);

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the type condition. */
	if (type == '0') {
		input = fopen(filesystem_name, "rb");

		/* Handles the input availability. */
		if (input == NULL) {
			warn_path("open", filesystem_name);

			/* Reports operation failure. */
			return -1;
		}
	}

	/* Handles a failed write all operation. */
	if (write_all(archive_file, &header, sizeof(header)) != 0 ||
	    (input != NULL &&
	     copy_stream(input, archive_file, (uint64_t)size) != 0) ||
	    pad_output((uint64_t)size) != 0) {
		warn_path("write archive member", stored_name);

		/* Handles the input availability. */
		if (input != NULL)
			fclose(input);

		/* Reports operation failure. */
		return -1;
	}

	/* With -t, reading the file does not leave a mark on its access time. */
	if (input != NULL && restore_access_time)
		restore_file_access_time(input, status);

	/* Handles a failed fclose operation. */
	if (input != NULL && fclose(input) != 0)
		warn_path("close", filesystem_name);

	/* Handles a failed S ISREG operation. */
	if (hardlink == NULL && S_ISREG(status->st_mode) &&
	    status->st_nlink > 1)
		(void)remember_link(status, stored_name);

	/* Names the member on -v. */
	if (verbose)
		fprintf(verbose_stream, "%s\n", stored_name);

	/* Reports successful completion. */
	return 0;
}

/*
 * Writes a pax extended header (type x) with the access time of the member
 * that follows: one record, "LENGTH atime=SECONDS\n", whose LENGTH counts
 * the whole record with its own digits.
 */
static int
write_access_header(
	const struct stat *status)
{
	struct tar_header header;
	char record[64];
	char body[48];
	int body_length;
	int length;
	int digits;
	int limit;
	int error;

	/* The record without its length, then the length that includes itself. */
	body_length = snprintf(body, sizeof(body), " atime=%lld\n",
			       (long long)status->st_atime);
	if (body_length < 0 || (size_t)body_length >= sizeof(body))
		return -1;

	/* The length counts its own digits: one more when they carry it over a power of ten. */
	digits = 1;
	limit = 10;
	while (body_length + digits >= limit) {
		digits++;
		limit *= 10;
	}

	/* The whole record. */
	length = snprintf(record, sizeof(record), "%d%s", body_length + digits,
			  body);
	if (length < 0 || (size_t)length >= sizeof(record))
		return -1;

	/* The header of the record, which a reader takes for the next member. */
	error = fill_header(&header, "PaxHeader", status, 'x', NULL,
			    (off_t)length);
	if (error != 0)
		return -1;

	/* The header, the record and its padding. */
	error = write_all(archive_file, &header, sizeof(header));
	if (error != 0)
		return -1;
	error = write_all(archive_file, record, (size_t)length);
	if (error != 0)
		return -1;
	error = pad_output((uint64_t)length);
	if (error != 0)
		return -1;

	/* Succeeded: the next header is the member's. */
	return 0;
}

/*
 * Puts the access time of a file that was read back as it was before.
 * A file the user may not change the times of keeps the time the read
 * gave it, without a word: -t asks only for what the permissions allow.
 */
static void
restore_file_access_time(
	FILE *input,
	const struct stat *status)
{
	struct timespec times[2];

	/* The access time of the status read before the file was opened; the modification time stays. */
	times[0] = status->st_atim;
	times[1].tv_sec = 0;
	times[1].tv_nsec = UTIME_OMIT;

	/* Sets the access time through the open file, ignoring a refusal. */
	(void)futimens(fileno(input), times);
}

/*
 * Notes that the member of a copy came from a regular file, so that the
 * reading half can link the destination to it.  A source reached through a
 * symbolic link (-H, -L) is linked to what the link names.  Returns 0, or
 * -1 when memory ran out; the file is then copied as without -l.
 */
static int
remember_copy_source(
	const char *member,
	const char *source,
	int through_link)
{
	struct copy_source *entry;

	/* Allocates the record. */
	entry = malloc(sizeof(*entry));
	if (entry == NULL)
		return -1;

	/* Copies the member's name, which the walk does not keep. */
	entry->member = strdup(member);
	if (entry->member == NULL) {
		free(entry);
		return -1;
	}

	/* Copies the source's name likewise. */
	entry->source = strdup(source);
	if (entry->source == NULL) {
		free(entry->member);
		free(entry);
		return -1;
	}

	/* Puts the record at the head of the list. */
	entry->through_link = through_link;
	entry->next = copy_sources;
	copy_sources = entry;

	/* Succeeded: the member's source is known. */
	return 0;
}

/*
 * Makes the destination file of a member a hard link to the source file
 * it was archived from, in place of copying it.  Returns 1 when the link
 * was made, and 0 when the file has to be copied: no source is known, or
 * the link could not be made (another file system, say).
 */
static int
link_copy_source(
	const char *member)
{
	const struct copy_source *entry;
	int different;
	int flags;
	int error;

	/* Only a copy with -l, which knows where it began, links. */
	if (!link_on_copy || copy_source_directory < 0)
		return 0;

	/* Finds the source the member came from. */
	for (entry = copy_sources; entry != NULL; entry = entry->next) {
		different = strcmp(entry->member, member);
		if (different == 0)
			break;
	}

	/* A member with no known source is copied. */
	if (entry == NULL)
		return 0;

	/* Clears the way for the link, as extraction would for the file. */
	error = make_parents(member);
	if (error == 0)
		error = remove_existing(member, 0);

	/* A way that cannot be cleared leaves the file to be copied. */
	if (error != 0)
		return 0;

	/* A source reached through a symbolic link is linked by what the link names. */
	flags = 0;
	if (entry->through_link)
		flags = AT_SYMLINK_FOLLOW;

	/* Links the destination to the source, found from the directory the copy began in. */
	error = linkat(copy_source_directory, entry->source, AT_FDCWD, member, flags);

	/* A link that cannot be made leaves the file to be copied. */
	if (error != 0)
		return 0;

	/* Succeeded: the file is the source's own. */
	return 1;
}

/* Forgets the sources a copy kept for -l. */
static void
forget_copy_sources(
	void)
{
	struct copy_source *entry;

	/* Releases each record. */
	while (copy_sources != NULL) {
		entry = copy_sources;
		copy_sources = entry->next;
		free(entry->member);
		free(entry->source);
		free(entry);
	}
}

/*
 * Reads the members of the archive being appended to, from its start, and
 * keeps the name and modification time of each, so that -u adds only the
 * files newer than what the archive has.  Returns 0, or -1 when the
 * archive cannot be read as far as its end blocks.
 */
static int
load_archived_times(
	void)
{
	struct extension extension;
	struct tar_header *header;
	struct archived_time *entry;
	uint64_t size;
	uint64_t mode;
	uint64_t mtime;
	uint64_t atime;
	uint64_t stored_checksum;
	unsigned computed_checksum;
	char *raw_name;
	char *linkname;
	unsigned char block[BLOCK_SIZE];
	int result;
	int is_end;
	int error;

	/* No extension header has been read yet. */
	memset(&extension, 0, sizeof(extension));

	/* Reads one header per member until the end blocks. */
	for (;;) {
		header = (struct tar_header *)block;
		result = read_all(archive_file, block, sizeof(block));

		/* An archive that ends before its end blocks cannot be appended to. */
		if (result != 1) {
			clear_extension(&extension);
			return -1;
		}

		/* The first zero block is where the new members begin. */
		is_end = zero_block(block);
		if (is_end) {
			clear_extension(&extension);
			return 0;
		}

		/* Refuses a header whose checksum is bad. */
		error = parse_octal(header->checksum, sizeof(header->checksum), &stored_checksum);
		computed_checksum = header_checksum(header);
		if (error != 0 || stored_checksum != computed_checksum) {
			clear_extension(&extension);
			return -1;
		}

		/* Refuses a header whose size is bad. */
		error = parse_octal(header->size, sizeof(header->size), &size);
		if (error != 0) {
			clear_extension(&extension);
			return -1;
		}

		/* Refuses a header whose mode is bad. */
		error = parse_octal(header->mode, sizeof(header->mode), &mode);
		if (error != 0) {
			clear_extension(&extension);
			return -1;
		}

		/* Refuses a header whose time is bad. */
		error = parse_octal(header->mtime, sizeof(header->mtime), &mtime);
		if (error != 0) {
			clear_extension(&extension);
			return -1;
		}

		/* An extension header describes the member that follows it. */
		if (header->type == 'x' || header->type == 'g' ||
		    header->type == 'L' || header->type == 'K') {
			error = read_extension(header->type, size, &extension);
			if (error != 0) {
				clear_extension(&extension);
				return -1;
			}

			/* The member it describes is the next header. */
			continue;
		}

		/* Resolves the member's name and time, as reading it would. */
		atime = UINT64_MAX;
		error = take_extension(&extension, header, &raw_name, &linkname, &size, &mtime, &atime);
		if (error != 0)
			return -1;

		/* The link target is not needed. */
		free(linkname);

		/* Allocates the record of the member's name and time. */
		entry = malloc(sizeof(*entry));
		if (entry == NULL) {
			free(raw_name);
			return -1;
		}

		/* Keeps the member's name and time. */
		entry->name = raw_name;
		entry->modification = mtime;
		entry->next = archived_times;
		archived_times = entry;

		/* Passes over the member's body. */
		error = skip_payload(size);
		if (error != 0)
			return -1;
	}
}

/*
 * Tells whether a file is to be added to the archive appended to with -u:
 * it is when the archive holds no member of its name, or its member is
 * older than the file.  Returns 1 to add it, else 0.
 */
static int
file_is_newer_than_archived(
	const char *name,
	uint64_t modification)
{
	const struct archived_time *entry;
	int different;
	int found;

	/* A member of the name that is not older than the file keeps the file out. */
	found = 0;
	for (entry = archived_times; entry != NULL; entry = entry->next) {
		different = strcmp(entry->name, name);
		if (different == 0 && entry->modification >= modification)
			found = 1;
	}

	/* A member as new as the file leaves the file out. */
	if (found)
		return 0;

	/* Succeeded: no member of the archive is as new as the file. */
	return 1;
}

/* Supports the known link operation. */
static const char *
known_link(
	const struct stat *status)
{
	struct hard_link *entry;

	/* Process each linked entry. */
	for (entry = links; entry != NULL; entry = entry->next) {
		/* Handles the entry condition. */
		if (entry->device == status->st_dev &&
		    entry->inode == status->st_ino)

			/* Returns the computed result. */
			return entry->name;
	}

	/* Reports that no result is available. */
	return NULL;
}

/* Supports the fill header operation. */
static int
fill_header(
	struct tar_header *header,
	const char *name,
	const struct stat *status,
	char type,
	const char *linkname,
	off_t size)
{
	unsigned checksum;
	uint64_t owner_id;
	uint64_t group_id;

	memset(header, 0, sizeof(*header));

	/* The owner and group IDs, the file's own unless -o replaced them. */
	owner_id = (uint64_t)status->st_uid;
	if (owner_override.have_uid)
		owner_id = owner_override.uid;
	group_id = (uint64_t)status->st_gid;
	if (owner_override.have_gid)
		group_id = owner_override.gid;

	/* Handles a failed split header name operation. */
	if (split_header_name(header, name) != 0 ||
	    format_octal(header->mode, sizeof(header->mode),
			 status->st_mode & 07777) ||
	    format_octal(header->uid, sizeof(header->uid), owner_id) ||
	    format_octal(header->gid, sizeof(header->gid), group_id) ||
	    format_octal(header->size, sizeof(header->size), (uint64_t)size) ||
	    format_octal(header->mtime, sizeof(header->mtime),
			 (uint64_t)status->st_mtime))

		/* Reports operation failure. */
		return -1;
	header->type = type;

	/* Handles the linkname availability. */
	if (linkname != NULL) {
		/* Handles a failed strlen operation. */
		if (strlen(linkname) > sizeof(header->linkname)) {
			errno = ENAMETOOLONG;

			/* Reports operation failure. */
			return -1;
		}
		memcpy(header->linkname, linkname, strlen(linkname));
	}
	memcpy(header->magic, "ustar", 5);
	memcpy(header->version, "00", 2);

	/* The owner's and the group's names, which a reader prefers to the IDs. */
	fill_owner_names(header, status);

	/* The checksum covers every field set above. */
	checksum = header_checksum(header);
	(void)snprintf(header->checksum, sizeof(header->checksum), "%06o",
		       checksum);
	header->checksum[6] = '\0';
	header->checksum[7] = ' ';

	/* Reports successful completion. */
	return 0;
}

/*
 * Fills the uname and gname fields.
 *
 * Each is the name of the file's owner or group, as ustar has them, or
 * what -o gave.  An ID with no name, or a name too long for the field,
 * leaves the field empty, and a reader takes the ID.
 */
static void
fill_owner_names(
	struct tar_header *header,
	const struct stat *status)
{
	/*
	 * A replaced ID takes the name given with it, or no name at all: the
	 * real owner's name next to a replaced ID would name a different
	 * owner, and would make the archive depend on who built it.
	 */
	if (owner_override.have_uname) {
		memcpy(header->uname, owner_override.uname, strlen(owner_override.uname));
	} else if (!owner_override.have_uid) {
		fill_file_owner_name(header, status);
	}

	/* The group's name likewise. */
	if (owner_override.have_gname) {
		memcpy(header->gname, owner_override.gname, strlen(owner_override.gname));
	} else if (!owner_override.have_gid) {
		fill_file_group_name(header, status);
	}
}

/*
 * Fills the uname field with the name of the file's owner, looked up again
 * only for another owner than the last one.
 */
static void
fill_file_owner_name(
	struct tar_header *header,
	const struct stat *status)
{
	struct passwd *user;
	size_t length;

	/* Looks the owner up when it is not the one found last. */
	if (!user_id_cache.valid || user_id_cache.id != (unsigned long)status->st_uid) {
		user_id_cache.valid = 1;
		user_id_cache.found = 0;
		user_id_cache.id = (unsigned long)status->st_uid;
		user = getpwuid(status->st_uid);
		length = 0;
		if (user != NULL)
			length = strlen(user->pw_name);
		if (user != NULL && length < sizeof(header->uname)) {
			memcpy(user_id_cache.name, user->pw_name, length + 1);
			user_id_cache.found = 1;
		}
	}

	/* A name found goes in the field; none leaves it empty. */
	if (user_id_cache.found)
		memcpy(header->uname, user_id_cache.name, strlen(user_id_cache.name));
}

/*
 * Fills the gname field with the name of the file's group, looked up again
 * only for another group than the last one.
 */
static void
fill_file_group_name(
	struct tar_header *header,
	const struct stat *status)
{
	struct group *group;
	size_t length;

	/* Looks the group up when it is not the one found last. */
	if (!group_id_cache.valid || group_id_cache.id != (unsigned long)status->st_gid) {
		group_id_cache.valid = 1;
		group_id_cache.found = 0;
		group_id_cache.id = (unsigned long)status->st_gid;
		group = getgrgid(status->st_gid);
		length = 0;
		if (group != NULL)
			length = strlen(group->gr_name);
		if (group != NULL && length < sizeof(header->gname)) {
			memcpy(group_id_cache.name, group->gr_name, length + 1);
			group_id_cache.found = 1;
		}
	}

	/* A name found goes in the field; none leaves it empty. */
	if (group_id_cache.found)
		memcpy(header->gname, group_id_cache.name, strlen(group_id_cache.name));
}

/* Supports the split header name operation. */
static int
split_header_name(
	struct tar_header *header,
	const char *name)
{
	size_t length;
	const char *slash;

	length = strlen(name);

	/* Checks the current data length. */
	if (length <= sizeof(header->name)) {
		memcpy(header->name, name, length);

		/* Reports successful completion. */
		return 0;
	}

	/* Process each remaining element. */
	for (slash = name + length; slash > name; slash--) {
		/* Handles the slash condition. */
		if (slash[-1] != '/')
			continue;

		/* Handles the slash condition. */
		if ((size_t)(slash - name - 1) <= sizeof(header->prefix) &&
		    length - (size_t)(slash - name) <= sizeof(header->name)) {
			memcpy(header->prefix, name,
			       (size_t)(slash - name - 1));
			memcpy(header->name, slash,
			       length - (size_t)(slash - name));

			/* Reports successful completion. */
			return 0;
		}
	}
	errno = ENAMETOOLONG;

	/* Reports operation failure. */
	return -1;
}

/* Supports the format octal operation. */
static int
format_octal(
	char *field,
	size_t length,
	uint64_t value)
{
	char temporary[32];
	int count;

	count = snprintf(temporary, sizeof(temporary), "%0*llo",
			     (int)length - 1, (unsigned long long)value);

	/* Checks the remaining item count. */
	if (count < 0 || (size_t)count >= length)
		return -1;
	memset(field, 0, length);
	memcpy(field, temporary, (size_t)count);

	/* Reports successful completion. */
	return 0;
}

/* Supports the header checksum operation. */
static unsigned
header_checksum(
	const struct tar_header *header)
{
	const unsigned char *bytes;
	unsigned sum;
	size_t index;

	/* Process each remaining element. */
	bytes = (const unsigned char *)header;
	sum = 0;
	for (index = 0; index < sizeof(*header); index++) {
		/* Handles a failed offsetof operation. */
		if (index >= offsetof(struct tar_header, checksum) &&
		    index < offsetof(struct tar_header, checksum) + 8)
			sum += ' ';
		else
			sum += bytes[index];
	}

	/* Returns the computed result. */
	return sum;
}

/* Supports the write all operation. */
static int
write_all(
	FILE *file,
	const void *buffer,
	size_t length)
{
	size_t count;
	const unsigned char *cursor;

	/* Process each remaining element. */
	cursor = buffer;
	while (length != 0) {
		count = fwrite(cursor, 1, length, file);

		/* Checks the remaining item count. */
		if (count == 0)
			return -1;

		/* What goes to the archive is counted, for the padding of -b. */
		if (file == archive_file)
			archive_bytes_written += (uint64_t)count;
		cursor += count;
		length -= count;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the copy stream operation. */
static int
copy_stream(
	FILE *input,
	FILE *output,
	uint64_t length)
{
	size_t wanted;
	unsigned char buffer[16384];

	/* Process each remaining element. */
	while (length != 0) {
		wanted = length < sizeof(buffer) ? (size_t)length : sizeof(buffer);

		/* Handles a failed read all operation. */
		if (read_all(input, buffer, wanted) != 1 ||
		    write_all(output, buffer, wanted) != 0)

			/* Reports operation failure. */
			return -1;
		length -= wanted;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the read all operation. */
static int
read_all(
	FILE *file,
	void *buffer,
	size_t length)
{
	int function_result;
	size_t count;
	unsigned char *cursor;

	/* Process each remaining element. */
	cursor = buffer;
	while (length != 0) {
		count = fread(cursor, 1, length, file);

		/* Checks the remaining item count. */
		if (count == 0) {
			/* Computes the function result. */
			function_result = feof(file) ? 0 : -1;

			/* Returns the computed result. */
			return function_result;
		}
		cursor += count;
		length -= count;
	}

	/* Reports operation failure. */
	return 1;
}

/* Supports the pad output operation. */
static int
pad_output(
	uint64_t length)
{
	int function_result;
	static const unsigned char zeros[BLOCK_SIZE];
	size_t padding;

	padding = (size_t)((BLOCK_SIZE - length % BLOCK_SIZE) % BLOCK_SIZE);

	/* Computes the function result. */
	function_result = padding == 0 ? 0 : write_all(archive_file, zeros, padding);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the remember link operation. */
static int
remember_link(
	const struct stat *status,
	const char *name)
{
	struct hard_link *entry;

	entry = malloc(sizeof(*entry));

	/* Handles the entry availability. */
	if (entry == NULL)
		return -1;
	entry->name = strdup(name);

	/* Handles the name availability. */
	if (entry->name == NULL) {
		free(entry);

		/* Reports operation failure. */
		return -1;
	}
	entry->device = status->st_dev;
	entry->inode = status->st_ino;
	entry->next = links;
	links = entry;

	/* Reports successful completion. */
	return 0;
}

/*
 * Ends the archive with its two zero blocks and flushes it.
 */
int
finish_archive(
	void)
{
	static const unsigned char zeros[BLOCK_SIZE * 2];
	uint64_t padding;
	size_t amount;
	int error;

	/* Writes the two zero blocks that end the archive. */
	error = write_all(archive_file, zeros, sizeof(zeros));

	/*
	 * With -b the archive is filled out with zeros to a whole number of
	 * blocks, the last one included.
	 */
	padding = 0;
	if (output_block_size != 0)
		padding = (output_block_size - archive_bytes_written % output_block_size) % output_block_size;

	/* Writes the padding a block of zeros at a time. */
	while (error == 0 && padding != 0) {
		amount = sizeof(zeros);
		if (padding < amount)
			amount = (size_t)padding;

		/* Writes one block of the padding. */
		error = write_all(archive_file, zeros, amount);
		padding -= amount;
	}

	/* Pushes the archive out to the file. */
	if (error == 0)
		error = fflush(archive_file);

	/* Handles a failed write all operation. */
	if (error != 0) {
		fprintf(stderr, "%s: could not finish archive: %s\n",
			program_name, strerror(errno));

		/* Reports operation failure. */
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Lists or extracts the members of the archive whose names match the
 * patterns (every member when there is none).
 */
int
read_archive(
	int extract,
	char **patterns,
	int pattern_count)
{
	int result;

	/* The umask applies to the mode bits of a member that does not keep them. */
	creation_mask = umask(0);
	(void)umask(creation_mask);

	/* With -n each pattern remembers whether it has selected its member. */
	pattern_used = NULL;
	if (select_first_only && pattern_count > 0) {
		pattern_used = calloc((size_t)pattern_count, 1);
		if (pattern_used == NULL)
			return -1;
	}

	/*
	 * Reads the members, then gives the directories their metadata, which
	 * the members created in them would otherwise have changed.
	 */
	result = read_members(extract, patterns, pattern_count);
	apply_deferred_directories();
	free(pattern_used);
	pattern_used = NULL;
	return result;
}

/* Lists or extracts the members of archive_file that match the patterns. */
static int
read_members(
	int extract,
	char **patterns,
	int pattern_count)
{
	struct member_metadata metadata;
	struct extension extension;
	struct tar_header *header;
	uint64_t size, mode, mtime, atime, stored_checksum;
	char *raw_name;
	char *name;
	char *linkname;
	int selected;
	int newer;
	int exists;
	char *renamed;
	int regular;
	int skip;
	int safe;
	int result;
	int error;
	unsigned char block[BLOCK_SIZE];
	int saw_zero;

	/* No extension header has been read yet. */
	memset(&extension, 0, sizeof(extension));

	/* Reads one header block per member until the end of the archive. */
	saw_zero = 0;
	for (;;) {
		header = (struct tar_header *)block;
		result = read_all(archive_file, block, sizeof(block));

		/* An archive that ends without the zero blocks is short. */
		if (result == 0) {
			clear_extension(&extension);

			/* Reports the end of the archive, or that it was cut. */
			return saw_zero ? 0 : -1;
		}

		/* Reports a read error. */
		if (result < 0) {
			clear_extension(&extension);
			return -1;
		}

		/* Two zero blocks in a row end the archive. */
		if (zero_block(block)) {
			/* Reports the end of the archive after the second one. */
			if (saw_zero) {
				clear_extension(&extension);
				return 0;
			}
			saw_zero = 1;
			continue;
		}
		saw_zero = 0;

		/* Refuses a header whose checksum or numeric fields are bad. */
		if (parse_octal(header->checksum, sizeof(header->checksum),
				&stored_checksum) != 0 ||
		    stored_checksum != header_checksum(header) ||
		    parse_octal(header->size, sizeof(header->size), &size) !=
			0 ||
		    parse_octal(header->mode, sizeof(header->mode), &mode) !=
			0 ||
		    parse_octal(header->mtime, sizeof(header->mtime), &mtime) !=
			0) {
			fprintf(stderr, "%s: corrupt archive header\n", program_name);
			clear_extension(&extension);

			/* Reports the corrupt header. */
			return -1;
		}

		/* An extension header describes the member that follows it. */
		if (header->type == 'x' || header->type == 'g' ||
		    header->type == 'L' || header->type == 'K') {
			error = read_extension(header->type, size, &extension);
			if (error != 0) {
				clear_extension(&extension);
				return -1;
			}

			/* The member it describes is the next header. */
			continue;
		}

		/* Resolves the member's name, link target, size and time. */
		atime = UINT64_MAX;
		error = take_extension(&extension, header, &raw_name, &linkname,
				       &size, &mtime, &atime);
		if (error != 0)
			return -1;

		/* Applies the -s substitutions to the name. */
		name = transform_name(raw_name);
		free(raw_name);
		if (name == NULL) {
			free(linkname);
			return -1;
		}

		/*
		 * Drops the leading components --strip-components asks to drop,
		 * from the target of a hard link too, which names another member.
		 */
		name = strip_name(name);
		if (header->type == '1' && strip_components != 0U) {
			linkname = strip_name(linkname);
			if (linkname == NULL)
				linkname = strdup("");
			if (linkname == NULL) {
				free(name);
				return -1;
			}
		}

		/*
		 * Selects the member: by the patterns as -c and -n bend them, and with
		 * -u only when it is newer than the file it would replace.
		 */
		selected = 0;
		newer = 1;
		if (name != NULL && update_only && extract)
			newer = member_is_newer(name, mtime);

		/* A member that -u leaves out is not offered to the patterns. */
		if (name != NULL && newer)
			selected = select_member(name, patterns, pattern_count);

		/* Decides whether the member is extracted or only passed over. */
		skip = 0;
		if (name == NULL) {
			/* A member whose whole name was dropped is passed over. */
			skip = 1;
		} else if (!extract) {
			/* Lists a selected member instead of extracting it, at length for tar -tv. */
			if (selected && list_long)
				list_member(header, name, linkname, size, mode, mtime);
			else if (selected)
				printf("%s\n", name);
			skip = 1;
		} else if (!selected) {
			skip = 1;
		} else {
			/* With -i the user may rename the member or leave it out. */
			if (rename_interactively) {
				renamed = interactive_name(name);
				free(name);
				name = renamed;
				if (name == NULL)
					skip = 1;
			}
		}

		/* Refuses a name that would escape the destination. */
		if (extract && selected && !skip) {
			safe = safe_path(name);
			if (!safe) {
				fprintf(stderr,
					"%s: refusing unsafe archive path: %s\n",
					program_name,
					name);
				exit_status = 1;
				skip = 1;
			}
		}

		/* With -k a file that already exists is left as it is. */
		if (extract && selected && !skip && keep_existing) {
			exists = path_exists(name);
			if (exists)
				skip = 1;
		}

		/* Passes over the body of a member that is not extracted. */
		if (skip) {
			free(name);
			free(linkname);
			error = skip_payload(size);
			if (error != 0)
				return -1;
			continue;
		}

		/* Names the member on -v. */
		if (verbose)
			fprintf(verbose_stream, "%s\n", name);

		/* Writes a regular member to standard output for tar -O, and passes over the rest. */
		if (extract_to_stdout) {
			regular = 0;
			if (header->type == '0' || header->type == '\0' || header->type == '7')
				regular = 1;
			if (regular) {
				error = copy_member_to_output(name, size);
			} else {
				error = skip_payload(size);
			}
			free(name);
			free(linkname);
			if (error != 0)
				return -1;
			continue;
		}

		/* Creates the member in the file system, with what -p keeps of its metadata. */
		read_metadata(header, mode, mtime, &metadata);
		if (atime != UINT64_MAX) {
			metadata.have_access = 1;
			metadata.access = (time_t)atime;
		}

		/* The member itself. */
		error = extract_member(header->type, name, linkname, size,
				       &metadata);
		free(name);
		free(linkname);
		if (error != 0)
			return -1;
	}
}

/* Creates one member of the archive from its resolved header fields. */
static int
extract_member(
	char type,
	const char *name,
	const char *linkname,
	uint64_t size,
	const struct member_metadata *metadata)
{
	int error;
	int linked;

	/* A regular file (7, contiguous, is one too) is its body; nothing else has one worth reading. */
	if (type == '0' || type == '\0' || type == '7') {
		/*
		 * A copy with -l links the file to its source in place of copying
		 * it; the body in the archive is then passed over.
		 */
		linked = link_copy_source(name);
		if (linked) {
			error = skip_payload(size);
			if (error != 0)
				return -1;

			/* Succeeded: the file is linked to its source. */
			return 0;
		}

		/* Extracts the file from the archive. */
		error = extract_regular(name, size, metadata);
		if (error != 0) {
			warn_path("extract", name);
			return -1;
		}

		/* Skips the padding after the body. */
		error = consume_padding(size);
		if (error != 0)
			return -1;

		/* Succeeded: the file is written. */
		return 0;
	}

	/* Passes over a body that a non-regular member should not have. */
	error = skip_payload(size);
	if (error != 0)
		return -1;

	/* Creates the directory, link or fifo the header describes. */
	if (type == '5') {
		extract_directory(name, metadata);
	} else if (type == '2') {
		extract_link(name, linkname, 1, metadata);
	} else if (type == '1') {
		extract_link(name, linkname, 0, metadata);
	} else if (type == '6') {
		extract_fifo(name, metadata);
	} else {
		fprintf(stderr, "%s: unsupported archive member type %c: %s\n",
			program_name, type, name);
		exit_status = 1;
	}

	/* Succeeded: a member that could not be made was reported, not fatal. */
	return 0;
}

/*
 * Creates a directory member, reusing a directory that already exists.
 * Anything else in its place (a symbolic link among them) is replaced, so
 * that the metadata never reaches through a link.  The metadata waits for
 * the end of the archive.
 */
static void
extract_directory(
	const char *name,
	const struct member_metadata *metadata)
{
	struct stat status;
	int is_directory;
	int error;

	/* The parents come first. */
	error = make_parents(name);
	if (error != 0) {
		warn_path("mkdir", name);
		return;
	}

	/* A directory already there is kept; anything else makes way. */
	error = lstat(name, &status);
	is_directory = 0;
	if (error == 0)
		is_directory = S_ISDIR(status.st_mode);
	if (error == 0 && !is_directory) {
		error = remove_existing(name, 0);
		if (error != 0) {
			warn_path("mkdir", name);
			return;
		}
	}

	/* Makes the directory, writable by its maker until its metadata is applied. */
	error = mkdir(name, 0700);
	if (error != 0 && errno != EEXIST) {
		warn_path("mkdir", name);
		return;
	}

	/* The mode, owner and times are given once the archive has been read. */
	defer_directory(name, metadata);
}

/* Remembers a directory whose metadata is applied after the last member. */
static void
defer_directory(
	const char *name,
	const struct member_metadata *metadata)
{
	struct deferred_directory *entry;

	/* The entry, with its own copy of the name. */
	entry = malloc(sizeof(*entry));
	if (entry == NULL) {
		warn_path("mkdir", name);
		return;
	}

	/* The name, which the archive's buffers do not keep. */
	entry->name = strdup(name);
	if (entry->name == NULL) {
		free(entry);
		warn_path("mkdir", name);
		return;
	}

	/* The newest first, so that a directory is done before its parent. */
	entry->metadata = *metadata;
	entry->next = deferred_directories;
	deferred_directories = entry;
}

/*
 * Gives each directory extracted its metadata, now that no member will be
 * created in it.  A name that is no longer a directory (a later member
 * replaced it) is left alone.
 */
static void
apply_deferred_directories(
	void)
{
	struct deferred_directory *entry;
	struct stat status;
	int is_directory;
	int error;

	/* Each directory, the last extracted first. */
	while (deferred_directories != NULL) {
		entry = deferred_directories;
		deferred_directories = entry->next;
		error = lstat(entry->name, &status);
		is_directory = 0;
		if (error == 0)
			is_directory = S_ISDIR(status.st_mode);
		if (is_directory)
			apply_metadata(entry->name, &entry->metadata, 0);
		free(entry->name);
		free(entry);
	}
}

/*
 * Creates a symbolic or hard link member in place of whatever is there.
 * A symbolic link holds its target as the archive gives it (absolute, or
 * with .. in it): nothing is extracted through a link, as make_parents
 * refuses a link among the parents.  A hard link names another member, so
 * its target must stay inside the destination.
 */
static void
extract_link(
	const char *name,
	const char *linkname,
	int symbolic,
	const struct member_metadata *metadata)
{
	const char *operation;
	int safe;
	int error;

	/* Names the kind of link in any warning. */
	if (symbolic)
		operation = "symlink";
	else
		operation = "hard link";

	/* Refuses a hard link to a file outside the destination. */
	if (!symbolic) {
		safe = safe_path(linkname);
		if (!safe) {
			fprintf(stderr, "%s: refusing unsafe hard link target: %s -> %s\n",
				program_name,
				name,
				linkname);
			exit_status = 1;
			return;
		}
	}

	/* Makes room for the link. */
	error = make_parents(name);
	if (error == 0)
		error = remove_existing(name, 0);
	if (error != 0) {
		warn_path(operation, name);
		return;
	}

	/* Makes the link of the requested kind; a hard link has its target's metadata. */
	if (symbolic) {
		error = symlink(linkname, name);
	} else {
		error = link(linkname, name);
	}

	/* A link that could not be made is reported and passed over. */
	if (error != 0) {
		warn_path(operation, name);
		return;
	}

	/* A symbolic link takes the owner and times (it has no mode of its own). */
	if (symbolic)
		apply_metadata(name, metadata, 1);
}

/* Creates a fifo member in place of whatever is there. */
static void
extract_fifo(
	const char *name,
	const struct member_metadata *metadata)
{
	int error;

	/* Makes room for the fifo, then makes it. */
	error = make_parents(name);
	if (error == 0)
		error = remove_existing(name, 0);
	if (error == 0)
		error = mkfifo(name, 0600);
	if (error != 0) {
		warn_path("fifo", name);
		return;
	}

	/* The mode, owner and times. */
	apply_metadata(name, metadata, 0);
}

/* Reads the body of an extension header into the pending extension. */
static int
read_extension(
	char type,
	uint64_t size,
	struct extension *extension)
{
	char *body;
	size_t length;
	int result;
	int error;

	/* Refuses a body too large to be a set of records or a name. */
	if (size > EXTENSION_MAX) {
		fprintf(stderr, "%s: extended header too large\n", program_name);
		return -1;
	}

	/* Reads the whole body with a terminator after it. */
	length = (size_t)size;
	body = malloc(length + 1);
	if (body == NULL)
		return -1;
	result = read_all(archive_file, body, length);
	if (result != 1) {
		free(body);
		return -1;
	}

	/* The terminator lets a name body be used as a string. */
	body[length] = '\0';

	/* Skips the padding after the body. */
	error = consume_padding(size);
	if (error != 0) {
		free(body);
		return -1;
	}

	/* A GNU long name (L) or long link name (K) is the body itself. */
	if (type == 'L') {
		free(extension->path);
		extension->path = body;
		return 0;
	}

	/* The later of two long link names wins, as for the path. */
	if (type == 'K') {
		free(extension->linkpath);
		extension->linkpath = body;
		return 0;
	}

	/*
	 * A global header (g) sets defaults for the rest of the archive.  GNU
	 * tar only puts a comment there, so its records are not applied.
	 */
	if (type == 'g') {
		free(body);
		return 0;
	}

	/* A pax extended header (x) is a list of records for the next member. */
	error = parse_extension_records(body, length, extension);
	free(body);
	if (error != 0) {
		fprintf(stderr, "%s: corrupt extended header\n", program_name);
		return -1;
	}

	/* Succeeded: the records are pending for the next member. */
	return 0;
}

/* Applies every "length key=value" record of a pax extended header. */
static int
parse_extension_records(
	const char *records,
	size_t length,
	struct extension *extension)
{
	size_t offset;
	size_t cursor;
	size_t record_length;
	size_t end;
	const char *key;
	size_t key_length;
	const char *value;
	size_t value_length;
	int error;

	/* Walks the records; each one starts with its own length in decimal. */
	offset = 0;
	while (offset < length) {
		record_length = 0;
		cursor = offset;
		while (cursor < length && records[cursor] >= '0' &&
		       records[cursor] <= '9') {
			/* Refuses a length that would not fit. */
			if (record_length > (SIZE_MAX - 9) / 10)
				return -1;
			record_length =
				record_length * 10 + (size_t)(records[cursor] - '0');
			cursor++;
		}

		/* The length is followed by one space. */
		if (cursor == offset || cursor >= length || records[cursor] != ' ')
			return -1;
		cursor++;

		/* The length counts the digits, the space and the newline. */
		if (record_length < cursor - offset + 1 ||
		    record_length > length - offset)
			return -1;
		end = offset + record_length - 1;
		if (records[end] != '\n')
			return -1;

		/* The key runs up to the equals sign, the value to the newline. */
		key = records + cursor;
		while (cursor < end && records[cursor] != '=')
			cursor++;
		if (cursor == end)
			return -1;
		key_length = (size_t)(records + cursor - key);
		value = records + cursor + 1;
		value_length = end - (cursor + 1);

		/* Keeps the record when it is one this reader understands. */
		error = apply_extension_record(key, key_length, value,
					       value_length, extension);
		if (error != 0)
			return -1;
		offset += record_length;
	}

	/* Succeeded: every record was well formed. */
	return 0;
}

/* Stores one extended header record that overrides a ustar field. */
static int
apply_extension_record(
	const char *key,
	size_t key_length,
	const char *value,
	size_t value_length,
	struct extension *extension)
{
	char *copy;
	int is_path;
	int is_linkpath;
	int is_size;
	int is_mtime;
	int is_atime;
	int error;

	/* Recognizes the keywords this reader applies. */
	is_path = key_is(key, key_length, "path");
	is_linkpath = key_is(key, key_length, "linkpath");
	is_size = key_is(key, key_length, "size");
	is_mtime = key_is(key, key_length, "mtime");
	is_atime = key_is(key, key_length, "atime");

	/* path and linkpath replace the name and link name of the member. */
	if (is_path || is_linkpath) {
		copy = malloc(value_length + 1);
		if (copy == NULL)
			return -1;
		memcpy(copy, value, value_length);
		copy[value_length] = '\0';

		/* The later of two records for the same field wins. */
		if (is_path) {
			free(extension->path);
			extension->path = copy;
		} else {
			free(extension->linkpath);
			extension->linkpath = copy;
		}

		/* Succeeded: the string waits for the next member. */
		return 0;
	}

	/* size is the true length of a body the octal field cannot hold. */
	if (is_size) {
		error = parse_decimal(value, value_length, &extension->size);
		if (error != 0)
			return -1;
		extension->have_size = 1;

		/* Succeeded: the size waits for the next member. */
		return 0;
	}

	/* mtime may carry a fraction; whole seconds are all this reader keeps. */
	if (is_mtime) {
		error = parse_decimal(value, value_length, &extension->mtime);
		if (error != 0)
			return -1;
		extension->have_mtime = 1;

		/* Succeeded: the time waits for the next member. */
		return 0;
	}

	/* atime likewise; it has no ustar field at all. */
	if (is_atime) {
		error = parse_decimal(value, value_length, &extension->atime);
		if (error != 0)
			return -1;
		extension->have_atime = 1;

		/* Succeeded: the time waits for the next member. */
		return 0;
	}

	/* Succeeded: any other keyword (uid, gid, charset, ...) is ignored. */
	return 0;
}

/* Reports whether a record keyword is the given word. */
static int
key_is(
	const char *key,
	size_t key_length,
	const char *word)
{
	size_t word_length;
	int difference;
	int same;

	/* The keyword must match the whole word, not just a prefix of it. */
	word_length = strlen(word);
	same = 0;
	if (key_length == word_length) {
		difference = memcmp(key, word, key_length);
		if (difference == 0)
			same = 1;
	}

	/* Reports the comparison. */
	return same;
}

/* Parses the whole-number part of a decimal record value. */
static int
parse_decimal(
	const char *text,
	size_t length,
	uint64_t *value)
{
	size_t index;
	unsigned digit;
	uint64_t result;

	/* Reads digits up to the end or a fraction point. */
	index = 0;
	result = 0;
	while (index < length && text[index] != '.') {
		/* Refuses a sign or any other non-digit. */
		if (text[index] < '0' || text[index] > '9')
			return -1;
		digit = (unsigned)(text[index] - '0');

		/* Refuses a number that does not fit. */
		if (result > (UINT64_MAX - digit) / 10)
			return -1;
		result = result * 10 + digit;
		index++;
	}

	/* An empty value is not a number. */
	if (index == 0)
		return -1;
	*value = result;

	/* Succeeded: the fraction, if any, is dropped. */
	return 0;
}

/*
 * Takes the member's name, link target, size and times from the pending
 * extension, else the ustar header; *atime is left alone when the archive
 * holds no access time.
 */
static int
take_extension(
	struct extension *extension,
	const struct tar_header *header,
	char **raw_name,
	char **linkname,
	uint64_t *size,
	uint64_t *mtime,
	uint64_t *atime)
{
	/* The extension's path replaces the ustar prefix and name. */
	if (extension->path != NULL) {
		*raw_name = extension->path;
		extension->path = NULL;
	} else {
		*raw_name = archive_name(header);
	}

	/* The extension's link path replaces the ustar link name. */
	if (extension->linkpath != NULL) {
		*linkname = extension->linkpath;
		extension->linkpath = NULL;
	} else {
		*linkname = header_linkname(header);
	}

	/* The extension's size and time replace the octal fields. */
	if (extension->have_size)
		*size = extension->size;
	if (extension->have_mtime)
		*mtime = extension->mtime;

	/* The access time is only in an extension. */
	if (extension->have_atime)
		*atime = extension->atime;
	clear_extension(extension);

	/* Reports an allocation failure with nothing left behind. */
	if (*raw_name == NULL || *linkname == NULL) {
		free(*raw_name);
		free(*linkname);
		return -1;
	}

	/* Succeeded: the caller owns both strings. */
	return 0;
}

/*
 * Fills a member's metadata from its header: the mode, the modification
 * time and, when -p keeps the owner, the owner.  A user or group name the
 * system knows is taken before the ID (ustar); an ID that cannot be read
 * leaves the owner as the extraction makes it.  No access time yet.
 */
static void
read_metadata(
	const struct tar_header *header,
	uint64_t mode,
	uint64_t mtime,
	struct member_metadata *metadata)
{
	uint64_t user;
	uint64_t group;
	uid_t named_user;
	gid_t named_group;
	size_t length;
	int found;
	int error;

	/* The mode and the time. */
	memset(metadata, 0, sizeof(*metadata));
	metadata->mode = (mode_t)mode;
	metadata->modification = (time_t)mtime;

	/* The owner is looked up only when it is to be kept. */
	if (!preserve_owner)
		return;

	/* The IDs. */
	error = parse_octal(header->uid, sizeof(header->uid), &user);
	if (error != 0)
		return;
	error = parse_octal(header->gid, sizeof(header->gid), &group);
	if (error != 0)
		return;
	metadata->user = (uid_t)user;
	metadata->group = (gid_t)group;
	metadata->have_owner = 1;

	/* The names, where the system knows them. */
	length = strnlen(header->uname, sizeof(header->uname));
	found = lookup_user(header->uname, length, &named_user);
	if (found)
		metadata->user = named_user;
	length = strnlen(header->gname, sizeof(header->gname));
	found = lookup_group(header->gname, length, &named_group);
	if (found)
		metadata->group = named_group;
}

/* Copies the ustar link name field as a terminated string. */
static char *
header_linkname(
	const struct tar_header *header)
{
	size_t length;
	char *linkname;

	/* The field is not terminated when the name fills it. */
	length = strnlen(header->linkname, sizeof(header->linkname));
	linkname = malloc(length + 1);
	if (linkname == NULL)
		return NULL;
	memcpy(linkname, header->linkname, length);
	linkname[length] = '\0';

	/* Succeeded: the caller owns the copy. */
	return linkname;
}

/* Frees what a pending extension holds and leaves it empty. */
static void
clear_extension(
	struct extension *extension)
{
	/* Drops the strings and forgets the numeric overrides. */
	free(extension->path);
	free(extension->linkpath);
	memset(extension, 0, sizeof(*extension));
}

/* Supports the zero block operation. */
static int
zero_block(
	const unsigned char *block)
{
	size_t index;

	/* Process each remaining element. */
	for (index = 0; index < BLOCK_SIZE; index++) {
		/* Handles the block condition. */
		if (block[index] != 0)
			return 0;
	}

	/* Reports operation failure. */
	return 1;
}

/* Supports the parse octal operation. */
static int
parse_octal(
	const char *field,
	size_t length,
	uint64_t *value)
{
	unsigned digit;
	size_t index;
	uint64_t result;

	/* Process each remaining element. */
	index = 0;
	result = 0;
	while (index < length && (field[index] == ' ' || field[index] == '\0'))
		index++;

	/* Process each remaining element. */
	for (; index < length && field[index] != '\0' && field[index] != ' ';
	     index++) {
		/* Handles the field condition. */
		if (field[index] < '0' || field[index] > '7')
			return -1;
		digit = (unsigned)(field[index] - '0');

		/* Checks the operation result. */
		if (result > (UINT64_MAX - digit) / 8)
			return -1;
		result = result * 8 + digit;
	}
	*value = result;
	/* Reports successful completion. */
	return 0;
}

/* Supports the archive name operation. */
static char *
archive_name(
	const struct tar_header *header)
{
	size_t prefix_length;
	size_t name_length;
	char *name;

	prefix_length = strnlen(header->prefix, sizeof(header->prefix));
	name_length = strnlen(header->name, sizeof(header->name));
	name = malloc(prefix_length + name_length + 2);

	/* Handles the name availability. */
	if (name == NULL)
		return NULL;

	/* Handles the prefix length condition. */
	if (prefix_length != 0) {
		memcpy(name, header->prefix, prefix_length);
		name[prefix_length++] = '/';
	}
	memcpy(name + prefix_length, header->name, name_length);
	name[prefix_length + name_length] = '\0';

	/* Returns the computed result. */
	return name;
}

/* Supports the transform name operation. */
static char *
transform_name(
	const char *name)
{
	int matched;
	char *next;
	struct substitution *rule;
	char *current;

	current = strdup(name);

	/* Handles the current availability. */
	if (current == NULL)
		return NULL;

	/* Process each linked entry. */
	for (rule = substitutions; rule != NULL; rule = rule->next) {
		next = replace_once(current, rule, &matched);
		free(current);

		/* Handles the next availability. */
		if (next == NULL)
			return NULL;
		current = next;

		/* Handles the matched condition. */
		if (matched)
			break;
	}

	/* Returns the computed result. */
	return current;
}

/* Supports the replace once operation. */
static char *
replace_once(
	const char *input,
	const struct substitution *rule,
	int *matched)
{
	size_t group_length;
	int group;
	regmatch_t *whole;
	const char *replacement;
	size_t prefix;
	regmatch_t matches[10];
	size_t capacity;
	size_t length;
	char *output;
	const char *cursor;

	capacity = strlen(input) + strlen(rule->replacement) + 32;
	length = 0;
	output = malloc(capacity);
	cursor = input;

	/* Handles the output availability. */
	if (output == NULL)
		return NULL;
	*matched = 0;
	do {
		whole = &matches[0];

		/* Handles a failed regexec operation. */
		if (regexec(&rule->expression, cursor, 10, matches, 0) != 0)
			break;
		*matched = 1;
		prefix = (size_t)whole->rm_so;
#define ENSURE(extra)                                                          \
	do {                                                                   \
		if ((extra) > SIZE_MAX - length - 1) {                         \
			free(output);                                          \
			return NULL;                                           \
		}                                                              \
		if (length + (extra) + 1 > capacity) {                         \
			size_t new_capacity = (length + (extra) + 1) * 2;      \
			char *new_output = realloc(output, new_capacity);      \
			if (new_output == NULL) {                              \
				free(output);                                  \
				return NULL;                                   \
			}                                                      \
			output = new_output;                                   \
			capacity = new_capacity;                               \
		}                                                              \
	} while (0)
		ENSURE(prefix);
		memcpy(output + length, cursor, prefix);
		length += prefix;

		/* Process each element required by the operation. */
		for (replacement = rule->replacement; *replacement != '\0';
		     replacement++) {
			group = -1;

			/* Handles the replacement condition. */
			if (*replacement == '&')
				group = 0;
			else if (*replacement == '\\' &&
				 replacement[1] >= '0' && replacement[1] <= '9')
				group = *++replacement - '0';
			else if (*replacement == '\\' && replacement[1] != '\0')
				replacement++;

			/* Handles the group condition. */
			if (group >= 0 && matches[group].rm_so >= 0) {
				group_length = (size_t)(matches[group].rm_eo -
			     matches[group].rm_so);
				ENSURE(group_length);
				memcpy(output + length,
				       cursor + matches[group].rm_so,
				       group_length);
				length += group_length;
			} else if (group < 0) {
				ENSURE(1);
				output[length++] = *replacement;
			}
		}
		cursor += whole->rm_eo;

		/* Handles the rule condition. */
		if (!rule->global || whole->rm_so == whole->rm_eo)
			break;
	} while (*cursor != '\0');
	ENSURE(strlen(cursor));
	strcpy(output + length, cursor);
#undef ENSURE

	/* Returns the computed result. */
	return output;
}

/*
 * Tells how a pattern selects a name: 1 when it matches the whole name,
 * 2 when it names a directory above it (for tar), and 0 when it does not.
 */
static int
pattern_selects(
	const char *pattern,
	const char *name)
{
	size_t length;
	int matched;
	int different;

	/* The pattern matches the whole name. */
	matched = fnmatch(pattern, name, 0);
	if (matched == 0)
		return 1;

	/* For tar, a pattern that names a directory selects what lies under it as well. */
	if (pattern_selects_subtree) {
		length = strlen(pattern);
		different = strncmp(pattern, name, length);
		if (different == 0 && name[length] == '/')
			return 2;
	}

	/* The pattern does not select the name. */
	return 0;
}

/*
 * Tells whether the patterns select a member of a name, as -c and -n bend
 * them.  With none every member is selected.  With -c a member is selected
 * when no pattern selects it.  With -n a pattern selects the first member
 * that matches it and no other, though what lies under a directory it
 * selected still is.  Returns 1 when the member is selected, else 0.
 */
static int
select_member(
	const char *name,
	char **patterns,
	int pattern_count)
{
	int index;
	int how;

	/* With no pattern every member is selected. */
	if (pattern_count == 0)
		return 1;

	/* Looks for a pattern that selects the member. */
	for (index = 0; index < pattern_count; index++) {
		how = pattern_selects(patterns[index], name);
		if (how == 0)
			continue;

		/* With -c a member a pattern selects is the one left out. */
		if (select_inverted)
			return 0;

		/* With -n a pattern that has selected its member selects no other. */
		if (select_first_only && how == 1 && pattern_used != NULL) {
			if (pattern_used[index])
				continue;

			/* The pattern has now selected its one member. */
			pattern_used[index] = 1;
		}

		/* Succeeded: the pattern selects the member. */
		return 1;
	}

	/* With -c what no pattern selects is what is wanted. */
	if (select_inverted)
		return 1;

	/* No pattern selects the member. */
	return 0;
}

/* Tells whether anything is at a path, a symbolic link itself counting. */
static int
path_exists(
	const char *path)
{
	struct stat status;
	int error;

	/* Looks at the path without following a link. */
	error = lstat(path, &status);
	if (error != 0)
		return 0;

	/* Succeeded: something is there. */
	return 1;
}

/*
 * Tells whether an archive member is newer than the file it would replace,
 * which -u requires.  A name with no file is one nothing is newer than.
 * Returns 1 when the member is to be taken, else 0.
 */
static int
member_is_newer(
	const char *name,
	uint64_t modification)
{
	struct stat status;
	int error;

	/* No file of the name means nothing to be older than. */
	error = lstat(name, &status);
	if (error != 0)
		return 1;

	/* A file with a time before the epoch is older than any member. */
	if (status.st_mtime < 0)
		return 1;

	/* A member no newer than the file leaves the file as it is. */
	if (modification <= (uint64_t)status.st_mtime)
		return 0;

	/* Succeeded: the member is newer than the file. */
	return 1;
}

/* Supports the skip payload operation. */
static int
skip_payload(
	uint64_t length)
{
	size_t amount;
	unsigned char buffer[4096];
	uint64_t total;

	/* Continue while the operation condition remains true. */
	total = length + (BLOCK_SIZE - length % BLOCK_SIZE) % BLOCK_SIZE;
	while (total != 0) {
		amount = total < sizeof(buffer) ? (size_t)total : sizeof(buffer);

		/* Handles a failed read all operation. */
		if (read_all(archive_file, buffer, amount) != 1)
			return -1;
		total -= amount;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the safe path operation. */
static int
safe_path(
	const char *path)
{
	const char *slash;
	const char *part;
	size_t length;

	part = path;

	/* Handles the path condition. */
	if (path[0] == '/' || path[0] == '\0')
		return 0;

	/* Continue while the operation condition remains true. */
	while (*part != '\0') {
		slash = strchr(part, '/');
		length = slash == NULL ? strlen(part)
				       : (size_t)(slash - part);

		/* Checks the current data length. */
		if (length == 2 && part[0] == '.' && part[1] == '.')
			return 0;
		part = slash == NULL ? part + length : slash + 1;
	}

	/* Reports operation failure. */
	return 1;
}

/* Supports the extract regular operation. */
static int
extract_regular(
	const char *path,
	uint64_t size,
	const struct member_metadata *metadata)
{
	char *template;
	size_t length;
	int descriptor;
	FILE *output;
	int failed;

	length = strlen(path) + 16;
	failed = 0;

	/* Handles a failed make parents operation. */
	if (make_parents(path) != 0)
		return -1;
	template = malloc(length);

	/* Handles the template availability. */
	if (template == NULL)
		return -1;
	(void)snprintf(template, length, "%s.pax.XXXXXX", path);
	descriptor = mkstemp(template);

	/* Checks the file descriptor. */
	if (descriptor < 0) {
		free(template);

		/* Reports operation failure. */
		return -1;
	}
	output = fdopen(descriptor, "wb");

	/* Handles the output availability. */
	if (output == NULL) {
		close(descriptor);
		unlink(template);
		free(template);

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed copy stream operation. */
	if (copy_stream(archive_file, output, size) != 0 || fclose(output) != 0)
		failed = 1;

	/* Handles an operation failure. */
	if (!failed && remove_existing(path, 0) != 0)
		failed = 1;

	/* Handles an operation failure. */
	if (!failed && rename(template, path) != 0)
		failed = 1;

	/* Handles an operation failure. */
	if (failed)
		unlink(template);
	else
		apply_metadata(path, metadata, 0);
	free(template);

	/* Returns the computed result. */
	return failed ? -1 : 0;
}

/* Supports the make parents operation. */
static int
make_parents(
	const char *path)
{
	char *copy;
	char *cursor;
	struct stat status;

	copy = strdup(path);

	/* Handles the copy availability. */
	if (copy == NULL)
		return -1;

	/* Process each element required by the operation. */
	for (cursor = copy + 1; *cursor != '\0'; cursor++) {
		/* Checks the current cursor position. */
		if (*cursor != '/')
			continue;
		*cursor = '\0';
		/* Handles a failed lstat operation. */
		if (lstat(copy, &status) == 0) {
			/* Handles a failed S ISDIR operation. */
			if (!S_ISDIR(status.st_mode) ||
			    S_ISLNK(status.st_mode)) {
				errno = ELOOP;
				free(copy);

				/* Reports operation failure. */
				return -1;
			}
		} else if (errno == ENOENT) {
			/* Handles a failed mkdir operation. */
			if (mkdir(copy, 0777) != 0) {
				free(copy);

				/* Reports operation failure. */
				return -1;
			}
		} else {
			free(copy);

			/* Reports operation failure. */
			return -1;
		}
		*cursor = '/';
	}
	free(copy);

	/* Reports successful completion. */
	return 0;
}

/* Supports the remove existing operation. */
static int
remove_existing(
	const char *path,
	int directory)
{
	int function_result;
	struct stat status;

	/* Handles a failed lstat operation. */
	if (lstat(path, &status) != 0)
		return errno == ENOENT ? 0 : -1;

	/* Handles the directory condition. */
	if (directory && S_ISDIR(status.st_mode))
		return 0;

	/* Computes the function result. */
	function_result = S_ISDIR(status.st_mode) ? rmdir(path) : unlink(path);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Gives an extracted file what -p keeps of its metadata (POSIX pax -p):
 * the owner first (changing the owner clears the set-ID bits), then the
 * mode, then the times.  A characteristic that cannot be kept is reported
 * and sets the exit status; the file stays.  A symbolic link takes the
 * owner and the times, not a mode.
 */
static void
apply_metadata(
	const char *path,
	const struct member_metadata *metadata,
	int symlink)
{
	struct timespec times[2];
	mode_t mode;
	int owner_kept;
	int link_flag;
	int error;

	/* A symbolic link is changed itself, not what it points to. */
	link_flag = 0;
	if (symlink)
		link_flag = AT_SYMLINK_NOFOLLOW;

	/* The archived owner, with -p o or e. */
	owner_kept = 0;
	if (preserve_owner && metadata->have_owner) {
		error = fchownat(AT_FDCWD, path, metadata->user, metadata->group,
				 link_flag);
		if (error != 0)
			warn_path("chown", path);
		else
			owner_kept = 1;
	}

	/*
	 * The mode: the archived bits with -p p or e, else those bits less the
	 * umask.  The set-ID bits stay only with the owner (or for tar).
	 */
	if (!symlink) {
		mode = metadata->mode & 07777;
		if (!preserve_mode)
			mode = metadata->mode & 0777 & ~creation_mask;
		if (!owner_kept && !keep_set_id)
			mode &= ~(mode_t)(S_ISUID | S_ISGID);
		error = chmod(path, mode);
		if (error != 0)
			warn_path("chmod", path);
	}

	/* The times kept; one not kept, or not in the archive, stays as created. */
	times[0].tv_sec = 0;
	times[0].tv_nsec = UTIME_OMIT;
	times[1] = times[0];
	if (preserve_access_time && metadata->have_access) {
		times[0].tv_sec = metadata->access;
		times[0].tv_nsec = 0;
	}

	/* The modification time is in every header. */
	if (preserve_time) {
		times[1].tv_sec = metadata->modification;
		times[1].tv_nsec = 0;
	}

	/* Sets them, unless neither is kept. */
	if (times[0].tv_nsec == UTIME_OMIT && times[1].tv_nsec == UTIME_OMIT)
		return;
	error = utimensat(AT_FDCWD, path, times, link_flag);
	if (error != 0)
		warn_path("set time", path);
}

/*
 * Looks up the user of a name (not terminated, length bytes).  Returns 1
 * with *user, or 0 when the name is empty or unknown.
 */
static int
lookup_user(
	const char *name,
	size_t length,
	uid_t *user)
{
	struct passwd *entry;
	size_t cached_length;
	int difference;

	/* An empty field names nobody, and a longer one cannot be in the cache. */
	if (length == 0 || length >= sizeof(user_name_cache.name))
		return 0;

	/* A name other than the last one is looked up. */
	difference = 1;
	if (user_name_cache.valid) {
		cached_length = strlen(user_name_cache.name);
		if (cached_length == length)
			difference = memcmp(user_name_cache.name, name, length);
	}

	/* The lookup, remembered whatever it finds. */
	if (difference != 0) {
		memcpy(user_name_cache.name, name, length);
		user_name_cache.name[length] = '\0';
		user_name_cache.valid = 1;
		user_name_cache.found = 0;
		entry = getpwnam(user_name_cache.name);
		if (entry != NULL) {
			user_name_cache.found = 1;
			user_name_cache.id = (unsigned long)entry->pw_uid;
		}
	}

	/* An unknown name gives no user. */
	if (!user_name_cache.found)
		return 0;

	/* Succeeded: the user the name has. */
	*user = (uid_t)user_name_cache.id;
	return 1;
}

/*
 * Looks up the group of a name (not terminated, length bytes).  Returns 1
 * with *group, or 0 when the name is empty or unknown.
 */
static int
lookup_group(
	const char *name,
	size_t length,
	gid_t *group)
{
	struct group *entry;
	size_t cached_length;
	int difference;

	/* An empty field names no group, and a longer one cannot be in the cache. */
	if (length == 0 || length >= sizeof(group_name_cache.name))
		return 0;

	/* A name other than the last one is looked up. */
	difference = 1;
	if (group_name_cache.valid) {
		cached_length = strlen(group_name_cache.name);
		if (cached_length == length)
			difference = memcmp(group_name_cache.name, name, length);
	}

	/* The lookup, remembered whatever it finds. */
	if (difference != 0) {
		memcpy(group_name_cache.name, name, length);
		group_name_cache.name[length] = '\0';
		group_name_cache.valid = 1;
		group_name_cache.found = 0;
		entry = getgrnam(group_name_cache.name);
		if (entry != NULL) {
			group_name_cache.found = 1;
			group_name_cache.id = (unsigned long)entry->gr_gid;
		}
	}

	/* An unknown name gives no group. */
	if (!group_name_cache.found)
		return 0;

	/* Succeeded: the group the name has. */
	*group = (gid_t)group_name_cache.id;
	return 1;
}

/* Supports the consume padding operation. */
static int
consume_padding(
	uint64_t size)
{
	int function_result;
	unsigned char padding[BLOCK_SIZE];
	size_t count;

	count = (size_t)((BLOCK_SIZE - size % BLOCK_SIZE) % BLOCK_SIZE);

	/* Computes the function result. */
	function_result = count == 0 || read_all(archive_file, padding, count) == 1 ? 0
									 : -1;

	/* Returns the computed result. */
	return function_result;
}

/*
 * Places a file opened for update just before the zero blocks that end
 * the archive it holds, so new members replace them.
 */
int
position_for_append(
	FILE *file)
{
	int function_result;
	struct tar_header *header;
	uint64_t size;
	off_t position;
	unsigned char block[BLOCK_SIZE];

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		header = (struct tar_header *)block;
		position = ftello(file);

		/* Handles a failed read all operation. */
		if (position < 0 || read_all(file, block, sizeof(block)) != 1)
			return -1;

		/* Handles the zero block condition. */
		if (zero_block(block)) {
			/* Obtains the fseeko result. */
			function_result = fseeko(file, position, SEEK_SET);

			/* Returns the computed result. */
			return function_result;
		}

		/* Handles a failed parse octal operation. */
		if (parse_octal(header->size, sizeof(header->size), &size) !=
			0 ||
		    size > (uint64_t)INT64_MAX)

			/* Reports operation failure. */
			return -1;
		size += (BLOCK_SIZE - size % BLOCK_SIZE) % BLOCK_SIZE;

		/* Handles a failed fseeko operation. */
		if (fseeko(file, (off_t)size, SEEK_CUR) != 0)
			return -1;
	}
}

/*
 * Drops the leading components --strip-components asks to drop from a
 * member's name, in place.  Returns the name, or NULL after freeing it
 * when nothing is left of it.
 */
static char *
strip_name(
	char *name)
{
	char *rest;
	char *slash;
	unsigned dropped;

	/* Nothing is dropped unless asked. */
	if (strip_components == 0U)
		return name;

	/* Passes over each component to drop, with the slashes after it. */
	rest = name;
	for (dropped = 0; dropped < strip_components; dropped++) {
		slash = strchr(rest, '/');
		if (slash == NULL) {
			free(name);
			return NULL;
		}
		rest = slash;
		while (*rest == '/')
			rest++;
	}

	/* A name that was only its leading components is gone. */
	if (*rest == '\0') {
		free(name);
		return NULL;
	}

	/* Moves what is left to the start of the name. */
	memmove(name, rest, strlen(rest) + 1U);

	/* Succeeded: the shortened name. */
	return name;
}

/*
 * Lists one member at length, as tar -tv does: its type and permissions,
 * owner and group, size, time of modification and name, and what a link
 * points to.
 */
static void
list_member(
	const struct tar_header *header,
	const char *name,
	const char *linkname,
	uint64_t size,
	uint64_t mode,
	uint64_t mtime)
{
	static const char permission_letters[] = "rwxrwxrwx";
	char permissions[11];
	char owner[33];
	char group[33];
	char date[32];
	uint64_t identifier;
	struct tm *broken;
	time_t seconds;
	size_t length;
	unsigned bit;
	int error;

	/* The type letter, as ls shows it; a hard link is h. */
	permissions[0] = '-';
	if (header->type == '5') {
		permissions[0] = 'd';
	} else if (header->type == '2') {
		permissions[0] = 'l';
	} else if (header->type == '1') {
		/* ls has no letter for a hard link, so pax shows it as the file it is. */
		if (!list_pax_form)
			permissions[0] = 'h';
	} else if (header->type == '6') {
		permissions[0] = 'p';
	} else if (header->type == '3') {
		permissions[0] = 'c';
	} else if (header->type == '4') {
		permissions[0] = 'b';
	}

	/* The nine permission bits, owner first. */
	for (bit = 0; bit < 9U; bit++) {
		permissions[bit + 1U] = '-';
		if ((mode & (0400U >> bit)) != 0U)
			permissions[bit + 1U] = permission_letters[bit];
	}
	permissions[10] = '\0';

	/* The owner's name, or the number when the archive gives no name. */
	length = strnlen(header->uname, sizeof(header->uname));
	memcpy(owner, header->uname, length);
	owner[length] = '\0';
	if (length == 0U) {
		identifier = 0;
		error = parse_octal(header->uid, sizeof(header->uid), &identifier);
		if (error != 0)
			identifier = 0;
		(void)snprintf(owner, sizeof(owner), "%llu", (unsigned long long)identifier);
	}

	/* The group's name, or the number when the archive gives no name. */
	length = strnlen(header->gname, sizeof(header->gname));
	memcpy(group, header->gname, length);
	group[length] = '\0';
	if (length == 0U) {
		identifier = 0;
		error = parse_octal(header->gid, sizeof(header->gid), &identifier);
		if (error != 0)
			identifier = 0;
		(void)snprintf(group, sizeof(group), "%llu", (unsigned long long)identifier);
	}

	/* The time of modification, in local time. */
	seconds = (time_t)mtime;
	broken = localtime(&seconds);
	date[0] = '\0';
	if (broken != NULL)
		(void)strftime(date, sizeof(date), "%Y-%m-%d %H:%M", broken);

	/* The line, with the target of a link after its name. */
	printf("%s %s/%s %9llu %s %s", permissions, owner, group, (unsigned long long)size, date, name);
	if (header->type == '2') {
		printf(" -> %s", linkname);
	} else if (header->type == '1') {
		if (list_pax_form)
			printf(" == %s", linkname);
		else
			printf(" link to %s", linkname);
	}
	printf("\n");
}

/* Writes a regular member's body to standard output, for tar -O. */
static int
copy_member_to_output(
	const char *name,
	uint64_t size)
{
	int error;

	/* Copies the body. */
	error = copy_stream(archive_file, stdout, size);
	if (error != 0) {
		warn_path("write", name);
		return -1;
	}

	/* Skips the padding after the body. */
	error = consume_padding(size);
	if (error != 0)
		return -1;

	/* Succeeded: the body is written. */
	return 0;
}
