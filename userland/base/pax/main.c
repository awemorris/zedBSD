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
#include <locale.h>
#include <pwd.h>
#include <regex.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/common/multibyte.h"
#include "userland/base/pax/archive.h"

/* The largest extension header body this reader accepts. */
#define EXTENSION_MAX 1048576U

/* The block size of a ustar or pax archive written without -b. */
#define DEFAULT_BLOCK_SIZE 10240U

/* The block size of a cpio archive written without -b. */
#define CPIO_DEFAULT_BLOCK_SIZE 5120U

/* The largest block size -b takes: the most a portable application may ask for. */
#define OUTPUT_BLOCK_MAX 32256U

/* The largest size or time the 11 octal digits of a ustar header field hold. */
#define USTAR_SIZE_MAX 077777777777ULL

/* The largest user or group ID the 7 octal digits of a ustar header field hold. */
#define USTAR_ID_MAX 07777777ULL

/*
 * The size of the buffer an extracted file's data is gathered in, so that it
 * reaches the file system in large whole-block writes, not in small pieces.
 */
#define EXTRACT_BUFFER_SIZE 65536U

/* The marks of a pattern: a member has matched it, and -n has selected its one member. */
#define PATTERN_MATCHED 1U
#define PATTERN_USED 2U

/* The characters that make a pattern one fnmatch must compare, not a plain name. */
#define PATTERN_SPECIALS "*?[\\"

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

/* How many lists the records of files are kept on, by name or i-node number, so that no search goes over all. */
#define RECORD_LISTS 4096U

struct hard_link {
	dev_t device;
	ino_t inode;
	char *name;
	struct hard_link *next;
};

/*
 * One -s replacement.
 *
 * The replacements are tried in the order they were given, and the first
 * that matches a name decides it.  A replacement that ends in p reports
 * what it did, and one that ends in S (and not in a later s) is also
 * applied to the contents of a symbolic link.
 */
struct substitution {
	regex_t expression;
	char *replacement;
	int global;
	int print;
	int link_contents;
	struct substitution *next;
};

/*
 * The name a -s replacement is building: its bytes so far and the room for
 * them.  It lives while one replacement is applied to one name.
 */
struct name_builder {
	char *text;
	size_t length;
	size_t capacity;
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
 * A pattern operand with no special character, which selects only the name
 * that is the same bytes, and so can be looked up instead of compared one by
 * one.  One stands for one operand; the table of them lives while an archive
 * is read, and points at the operand's own text, which outlives the table.
 */
struct literal_pattern {
	const char *name;
	int index;
};

/*
 * What the extension headers before a member say about it.
 *
 * A pax extended header (type x) or a GNU long name header (type L or K)
 * describes the ustar header that follows it.  What it holds collects
 * here and is taken by that next member, which empties it again.  The
 * records of a pax header are kept as they are, and the member resolves
 * them against the global header, the -o options and its own header.
 */
struct extension {
	char *path;			/* a GNU long name */
	char *linkpath;		/* a GNU long link name */
	struct keyword_record *records;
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
 * without write permission would keep them from being created.  An entry is on
 * the list of all of them, and on that of the names with its hash.
 */
struct deferred_directory {
	char *name;
	struct member_metadata metadata;
	struct deferred_directory *next;
	struct deferred_directory *next_of_hash;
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

/* Whether a pattern also selects the member whose name it is, whatever special characters it holds (tar). */
int pattern_is_name;

/*
 * How many leading components of each member's name are dropped when it
 * is extracted or listed (tar --strip-components).  A member left with
 * no name is passed over.
 */
unsigned strip_components;

static struct hard_link *links[RECORD_LISTS];
static struct substitution *substitutions;

/* The directories whose metadata is applied when the archive has been read. */
static struct deferred_directory *deferred_directories;

/* The same directories by the hash of the name, to find one the archive has again. */
static struct deferred_directory *deferred_by_hash[RECORD_LISTS];

/* The umask, which a member whose mode bits are not kept is subject to. */
static mode_t creation_mask;

/*
 * Whether each member written carries its access time in a pax extended
 * header: set while pax -rw copies, so that -p e and -p a can keep it.
 */
static int write_access_times;

/*
 * Whether a directory is archived as its own entry only (-d), so that the
 * caller's list of names decides every member, and selected from an archive
 * without what lies under it.  pax sets it while the command line is parsed
 * and keeps it for the run; tar sets it for each operand it archives.
 */
int write_no_descent;

/*
 * Whether the members written carry pax extended headers: the records a
 * name, a size or an owner too large for the ustar header needs, those of
 * -o, and the times.  It is set for a write in the pax format and for a
 * copy, and is zero for a ustar archive, which has no extended header.
 */
static int write_extended;

/*
 * Whether the numbers a ustar header field cannot hold are left as zero in
 * the header, because an extended header record carries them.  It is set
 * while a header of a member is filled when write_extended is.
 */
static int clip_header_numbers;

/*
 * How many global extended headers the archive being written has had, which
 * -o globexthdr.name numbers its names by.
 */
static unsigned global_header_count;

/*
 * Whether the -s replacements are left alone.  A copy applies them while it
 * writes the files and must not apply them again when it reads them back.
 */
static int skip_substitutions;

/*
 * The records of the global extended headers read so far, which hold for the
 * members after them until another global header gives a keyword a new value.
 * Emptied when an archive is begun.
 */
static struct keyword_record *archive_global_records;

/*
 * The records in effect for the member read last: the global header, -o,
 * the member's own extended header and -o keyword:=value, merged by their
 * precedence.  The listing of the member reads it, and the next member
 * replaces it.
 */
static struct keyword_record *current_records;

/* The owners looked up last: by ID when writing, by name when extracting. */
static struct name_cache user_name_cache;
static struct name_cache group_name_cache;
static struct name_cache user_id_cache;
static struct name_cache group_id_cache;

/*
 * Whether the archive being written or read is in the cpio format (-x cpio
 * for a write; found from the first header for a read).  Its members have
 * no padding, and it ends with a trailer member instead of zero blocks.
 */
static int cpio_format;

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
 * How many bytes have been read from archive_file so far.  The end of a
 * member is found by it when the extraction of the member stops early.
 */
static uint64_t archive_bytes_read;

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
 * What has become of each pattern operand, as PATTERN_ bits: whether some
 * member has matched it, and whether -n has used it up.  Allocated for the
 * archive being read and empty (NULL) the rest of the time.
 */
static unsigned char *pattern_marks;

/*
 * The pattern operands with no special character, sorted by name and then by
 * the order they were given, so that the names equal to a part of a member's
 * name are found by a binary search.  Built with pattern_marks for the archive
 * being read; NULL the rest of the time.
 */
static struct literal_pattern *literal_patterns;
static int literal_count;

/*
 * The indexes of the operands that hold a special character, which are compared
 * with each member by fnmatch.  A name that holds one, as [id] may, is compared
 * with every member too.  It lives as long as literal_patterns.
 */
static int *special_patterns;
static int special_count;

/*
 * Whether the user has been told that names lose what is up to their last ..
 * part.  Set by the first name that does, so that it is said once in a run.
 */
static int parents_dropped;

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
static struct archived_time *archived_times[RECORD_LISTS];

/*
 * The regular files a copy with -l may link to, kept while the copy runs,
 * and the directory the copy was started in, which their names are relative
 * to.  The directory is -1 outside a copy.
 */
static struct copy_source *copy_sources[RECORD_LISTS];
static int copy_source_directory = -1;

static void hold_standard_descriptors(void);
static int add_substitution(const char *argument);
static int parse_block_size(const char *argument, size_t *size);
static int check_option_modes(const unsigned char *given, int mode);
static int walk_tree(const char *filesystem_name, const char *stored_name, const struct tree_ancestor *ancestors, int operand, dev_t root_device);
static int crosses_device(dev_t root_device, const struct stat *status);
static int is_own_ancestor(const struct tree_ancestor *ancestors, const struct stat *status);
static char *interactive_name(const char *name);
static int path_exists(const char *path);
static int member_is_newer(const char *name, uint64_t modification);
static int index_patterns(char **patterns, int pattern_count);
static int compare_literals(const void *first, const void *second);
static int find_literal(const char *name);
static size_t without_slashes(const char *name, size_t length);
static size_t part_above(const char *name, size_t length);
static int select_member(char *name, char **patterns, int pattern_count, int found);
static int note_matches(char *name, char **patterns);
static int mark_literals(char *name);
static int load_archived_times(void);
static int load_cpio_times(void);
static int archive_format_differs(FILE *file, int want_cpio);
static int write_cpio_member(const char *filesystem_name, const char *stored_name, const struct stat *status, char type, const char *link_target, off_t size);
static void fill_cpio_header(struct tar_header *header, const struct cpio_member *member);
static int next_header(unsigned char *block, struct cpio_member *member, int *first);
static uint64_t payload_padding(uint64_t length);
static int file_is_newer_than_archived(const char *name, uint64_t modification);
static void restore_file_access_time(FILE *input, const struct stat *status);
static size_t name_list(const char *name, size_t length);
static int remember_copy_source(const char *member, const char *source, int through_link);
static int link_copy_source(const char *member);
static void forget_copy_sources(void);
static void usage(void);
static int copy_operands(char **operands, int count, const char *destination);
static int write_operands(char **operands, int count);
static void write_standard_input_names(void);
static int write_member(const char *filesystem_name, const char *stored_name, const struct stat *status);
static const char *known_link(const struct stat *status);
static int fill_header(struct tar_header *header, const char *name, const struct stat *status, char type, const char *linkname, off_t size);
static int split_header_name(struct tar_header *header, const char *name);
static int format_octal(char *field, size_t length, uint64_t value);
static unsigned header_checksum(const struct tar_header *header);
static int pad_output(uint64_t length);
static int remember_link(const struct stat *status, const char *name);
static int parse_preserve(const char *string);
static int name_fits_header(const char *name);
static int has_high_byte(const char *name);
static void format_time_value(char *text, size_t size, time_t seconds, long nanoseconds);
static int build_member_records(struct record_buffer *buffer, const char *stored_name, const char *link_target, const struct stat *status, uint64_t size, int *skipped);
static int write_extended_header(char type, const char *path, const struct stat *status, const struct record_buffer *records);
static int write_global_header(void);
static char *transform_link(const char *name);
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
static int same_file(const char *first, const char *second);
static void extract_fifo(const char *name, const struct member_metadata *metadata);
static int read_extension(char type, uint64_t size, struct extension *extension);
static int parse_extension_records(const char *records, size_t length, struct keyword_record **target);
static int store_extension_record(const char *key, size_t key_length, const char *value, size_t value_length, struct keyword_record **target);
static int parse_decimal(const char *text, size_t length, uint64_t *value);
static int merge_records(const struct extension *extension, struct keyword_record **merged);
static int take_extension(struct extension *extension, const struct tar_header *header, char **raw_name, char **linkname, uint64_t *size, uint64_t *mtime, uint64_t *atime, int *untranslatable);
static void overlay_owner_records(struct tar_header *header);
static char *apply_substitutions(const char *name, int links_only, int report);
static char *transform_target(const char *name);
static char *header_linkname(const struct tar_header *header);
static void clear_extension(struct extension *extension);
static int zero_block(const unsigned char *block);
static int parse_octal(const char *field, size_t length, uint64_t *value);
static char *archive_name(const struct tar_header *header);
static char *transform_name(const char *name);
static char *replace_once(const char *input, const struct substitution *rule, int *matched);
static int name_append(struct name_builder *name, const char *bytes, size_t count);
static size_t pattern_selects(const char *pattern, char *name);
static int skip_payload(uint64_t length);
static int skip_to(uint64_t position);
static int safe_path(const char *path);
static int extract_regular(const char *path, uint64_t size, const struct member_metadata *metadata);
static int make_parents(const char *path);
static int check_parents(const char *path, int create);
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

	/* The patterns follow the locale of the environment (XCU pax, LC_CTYPE and LC_COLLATE). */
	(void)setlocale(LC_ALL, "");

	/* The archive must not become standard input, output or error, where other data goes. */
	hold_standard_descriptors();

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
			/* Takes a directory as its own entry only. */
			write_no_descent = 1;
			break;
		case 'o':
			/* Takes the keywords of the option, in the order they are given. */
			error = parse_pax_option(optarg);
			if (error != 0)
				return 2;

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
	if (mode == RUN_MODE_WRITE && strcmp(format, "cpio") == 0)
		cpio_format = 1;
	if (mode == RUN_MODE_WRITE && output_block_size == 0) {
		if (cpio_format)
			output_block_size = CPIO_DEFAULT_BLOCK_SIZE;
		else
			output_block_size = DEFAULT_BLOCK_SIZE;
	}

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

	/* A list format is checked before any member is listed. */
	if (pax_options.listopt != NULL) {
		error = listopt_render(pax_options.listopt, NULL, NULL);
		if (error != 0) {
			fprintf(stderr, "pax: invalid listopt format: %s\n", pax_options.listopt);
			return 2;
		}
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
	if (strcmp(format, "ustar") != 0 && strcmp(format, "pax") != 0 &&
	    strcmp(format, "cpio") != 0) {
		fprintf(stderr, "pax: unsupported archive format: %s\n",
			format);

		/* Reports operation failure. */
		return 2;
	}

	/* The extended headers of -o and of the long names are the pax format's; a ustar archive has none. */
	if (write_mode && !read_mode) {
		write_extended = strcmp(format, "pax") == 0;
		if (!write_extended && pax_options.pax_only_given) {
			fprintf(stderr, "pax: warning: -o keywords other than listopt and the owner fields apply to the pax format only; ignored\n");
		}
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

			/* An archive in another format than the one asked for is not appended to. */
			if (append_mode) {
				error = archive_format_differs(archive_file, cpio_format);
				if (error != 0) {
					fprintf(stderr,
						"pax: cannot append: %s is not a %s archive\n",
						archive_name_value,
						cpio_format ? "cpio" : "ustar or pax");
					fclose(archive_file);
					return 1;
				}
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
			if (append_mode && cpio_format)
				error = cpio_position_for_append(archive_file);
			else if (append_mode)
				error = position_for_append(archive_file);
			else
				error = 0;
			if (error != 0) {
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
	error = read_archive(read_mode, argv + optind, argc - optind);
	if (error < 0)
		fprintf(stderr, "pax: archive read failed\n");
	if (error != 0)
		exit_status = 1;

	/* Handles a failed fclose operation. */
	if (archive_file != stdin && fclose(archive_file) != 0)
		exit_status = 1;

	/* A list that was not written whole is a failure. */
	check_standard_output();

	/* Returns the computed result. */
	return exit_status;
}

/*
 * Opens /dev/null on each of the descriptors 0, 1 and 2 that is closed, so
 * that no file opened later takes its number.  An archive there would get the
 * names of -v or the messages, or be replaced when gzip is given its input.
 * It is opened for the direction the descriptor is not used in, so that
 * using it still fails.
 */
static void
hold_standard_descriptors(
	void)
{
	int descriptor;
	int flags;
	int opened;

	/* Opening takes the lowest number that is free, which is the one looked at. */
	for (descriptor = STDIN_FILENO; descriptor <= STDERR_FILENO; descriptor++) {
		flags = fcntl(descriptor, F_GETFD);
		if (flags >= 0)
			continue;

		/* Standard input is the one that is read. */
		if (descriptor == STDIN_FILENO)
			opened = open("/dev/null", O_WRONLY);
		else
			opened = open("/dev/null", O_RDONLY);

		/* Without /dev/null the command runs with what it was given. */
		if (opened < 0)
			return;
	}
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
	struct substitution *last;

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

	/*
	 * Takes the flags after the last delimiter: g replaces every match, p
	 * reports the replacement, S applies it to the contents of a symbolic
	 * link as well and s does not.  The later of s and S decides.
	 */
	for (replacement_end++; *replacement_end != '\0'; replacement_end++) {
		/* Handles the replacement end condition. */
		if (*replacement_end == 'g')
			rule->global = 1;
		else if (*replacement_end == 'p')
			rule->print = 1;
		else if (*replacement_end == 's')
			rule->link_contents = 0;
		else if (*replacement_end == 'S')
			rule->link_contents = 1;
		else {
			regfree(&rule->expression);
			free(rule->replacement);
			free(rule);

			/* Reports operation failure. */
			return -1;
		}
	}

	/* The replacements are tried in the order they were given. */
	rule->next = NULL;
	if (substitutions == NULL) {
		substitutions = rule;
	} else {
		last = substitutions;
		while (last->next != NULL)
			last = last->next;
		last->next = rule;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the usage operation. */
static void
usage(
	void)
{
	fprintf(stderr,
		"usage: pax [-cdnv] [-H|-L] [-f archive] [-o option] [-s replacement] [pattern ...]\n"
		"       pax -r [-c|-n] [-dikuv] [-H|-L] [-f archive] [-o option] [-p string] [-s replacement] [pattern ...]\n"
		"       pax -w [-adituvX] [-H|-L] [-b blocksize] [-f archive] [-x format] [-o option] [-s replacement] [file ...]\n"
		"       pax -rw [-dikltuvX] [-H|-L] [-o option] [-p string] [-s replacement] [file ...] directory\n"
		"       options: keyword[[:]=value][,...]: delete= exthdr.name= globexthdr.name= invalid= linkdata\n"
		"                listopt= times uid= gid= uname= gname= and the pax extended header keywords\n");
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
	write_extended = 1;
	error = write_operands(operands, count);
	write_access_times = 0;
	write_extended = 0;

	/* The replacements of -s were applied to the names written; the read back does not apply them again. */
	skip_substitutions = 1;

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
	error = read_archive(1, NULL, 0);
	copy_source_directory = -1;
	skip_substitutions = 0;
	forget_copy_sources();

	/* A copy that stopped before the last file is a failure of its own. */
	if (error < 0)
		fprintf(stderr, "pax: archive read failed\n");
	if (error != 0)
		exit_status = 1;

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
	int error;

	/* The records of -o keyword=value open the archive in a global header. */
	error = write_global_header();
	if (error != 0) {
		warn_path("write archive member", "global extended header");
		return -1;
	}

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
 * Everything up to the last .. part, the leading slashes and the leading ./
 * parts are dropped, so the archive extracts relative to wherever it is read;
 * a path of only those is ".".  The first name of a run that loses a .. part
 * is told of on standard error; the exit status does not change by it.
 */
const char *
portable_name(
	const char *name)
{
	const char *part;
	const char *stored;
	size_t length;

	/* A name with .. in it would not be extracted; what follows the last one stays inside. */
	stored = name;
	part = name;
	while (*part != '\0') {
		length = strcspn(part, "/");
		if (length == 2U && part[0] == '.' && part[1] == '.')
			stored = part + length;
		part += length;
		if (*part == '/')
			part++;
	}

	/* Files of different directories can come to have one name by this, so it is said once. */
	if (stored != name && !parents_dropped) {
		fprintf(stderr, "%s: names are stored without everything up to their last ..\n", program_name);
		parents_dropped = 1;
	}
	name = stored;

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
 * is a directory.  The slashes after the stored name are not kept.
 */
int
write_tree(
	const char *filesystem_name,
	const char *stored_name)
{
	char *name;
	size_t length;
	int error;

	/* A name and the same name with slashes after it are one member's. */
	length = strlen(stored_name);
	while (length > 1U && stored_name[length - 1U] == '/')
		length--;
	name = strndup(stored_name, length);
	if (name == NULL) {
		warn_path("archive", filesystem_name);
		return -1;
	}

	/* Walks the operand as the root of its file hierarchy. */
	error = walk_tree(filesystem_name, name, NULL, 1, 0);
	free(name);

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
	char *substituted;
	const char *member_name;
	const char *separator;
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
	 * -u; then -s changes the name of a file that is kept, and the user
	 * may rename it or leave it out with -i.
	 */
	member_name = stored_name;
	substituted = NULL;
	renamed = NULL;
	newer = 1;
	if (update_only)
		newer = file_is_newer_than_archived(stored_name, (uint64_t)status.st_mtime);

	/* With -s the replacements change the name; a file whose name becomes empty is left out. */
	if (newer && substitutions != NULL && !skip_substitutions) {
		substituted = transform_name(stored_name);
		if (substituted == NULL) {
			exit_status = 1;
			return -1;
		}
		if (substituted[0] == '\0')
			newer = 0;
		else
			member_name = substituted;
	}

	/* With -i the user may rename the member or leave it out. */
	if (newer && rename_interactively) {
		renamed = interactive_name(member_name);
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

	/* The names the replacements and the user gave are not needed once the member is written. */
	free(substituted);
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

	/* An operand may end with a slash, which the names under it do not repeat. */
	separator = "/";
	fs_length = strlen(filesystem_name);
	if (filesystem_name[fs_length - 1U] == '/')
		separator = "";

	/* Archives each file of the directory. */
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
		(void)snprintf(child_fs, fs_length, "%s%s%s", filesystem_name,
			       separator, entry->d_name);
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

	/* An end typed after some text ends this answer only. */
	clearerr(terminal);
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

/*
 * Pushes out what was written to standard output.  When some of it could not
 * be written, now or earlier, reports it and records the failure in the exit
 * status.
 */
void
check_standard_output(
	void)
{
	int failed;
	int error;

	/* Writes what the stream still holds. */
	error = fflush(stdout);
	if (error != 0) {
		warn_path("write", "standard output");
		return;
	}

	/* A write that failed earlier left its mark, though no longer its reason. */
	failed = ferror(stdout);
	if (failed) {
		fprintf(stderr, "%s: standard output was not written whole\n", program_name);
		exit_status = 1;
	}
}

/*
 * Writes one member: its extended header when it needs one, its ustar
 * header, and its contents.
 */
static int
write_member(
	const char *filesystem_name,
	const char *stored_name,
	const struct stat *status)
{
	ssize_t count;
	struct tar_header header;
	char linkname[PATH_MAX + 1];
	char header_name[sizeof(header.name) + 1];
	char header_link[sizeof(header.linkname) + 1];
	const char *hardlink;
	const char *link_target;
	const char *name_in_header;
	const char *link_in_header;
	char *replaced;
	char type;
	off_t size;
	FILE *input;
	int copies_contents;
	int skipped;
	int error;
	struct record_buffer records;

	hardlink = NULL;
	size = 0;
	input = NULL;
	memset(&records, 0, sizeof(records));

	/* Handles a failed S ISREG operation. */
	if (S_ISREG(status->st_mode)) {
		/* Checks the operation status. */
		if (status->st_nlink > 1 && !cpio_format)
			hardlink = known_link(status);
		type = hardlink == NULL ? '0' : '1';
		size = hardlink == NULL ? status->st_size : 0;

		/* With -o linkdata a hard link carries the contents of its file too. */
		if (hardlink != NULL && write_extended && pax_options.link_data)
			size = status->st_size;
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

		/* With -s ... S the replacements change what the link holds as well. */
		if (!skip_substitutions && substitutions != NULL) {
			replaced = transform_link(linkname);
			if (replaced != NULL && strlen(replaced) <= PATH_MAX) {
				strcpy(linkname, replaced);
			}
			free(replaced);
		}
	} else if (S_ISFIFO(status->st_mode)) {
		type = '6';
	} else {
		fprintf(stderr, "%s: unsupported file type: %s\n",
			program_name, filesystem_name);
		exit_status = 1;

		/* Reports operation failure. */
		return -1;
	}

	/* What a link member names: the first member of its file, or what a symbolic link holds. */
	link_target = NULL;
	if (type == '1')
		link_target = hardlink;
	else if (type == '2')
		link_target = linkname;

	/* A cpio archive has its own layout: the links of a file are told by the numbers of its header. */
	if (cpio_format) {
		error = write_cpio_member(filesystem_name, stored_name, status, type, link_target, size);
		return error;
	}

	/* The names as the ustar header holds them, cut to fit when an extended header carries them whole. */
	name_in_header = stored_name;
	link_in_header = link_target;
	if (write_extended) {
		if (!name_fits_header(stored_name)) {
			memcpy(header_name, stored_name, sizeof(header.name));
			header_name[sizeof(header.name)] = '\0';
			name_in_header = header_name;
		}
		if (link_target != NULL && strlen(link_target) > sizeof(header.linkname)) {
			memcpy(header_link, link_target, sizeof(header.linkname));
			header_link[sizeof(header.linkname)] = '\0';
			link_in_header = header_link;
		}
	}

	/*
	 * The contents of a regular file, and of a hard link when -o linkdata
	 * asks for them.  All that can leave the member out comes before the
	 * first write: an extended header alone would be the next member's.
	 */
	copies_contents = type == '0' || (type == '1' && size != 0);
	if (copies_contents) {
		input = fopen(filesystem_name, "rb");

		/* Handles the input availability. */
		if (input == NULL) {
			warn_path("open", filesystem_name);

			/* Reports operation failure. */
			return -1;
		}
	}

	/* In the pax format, what the ustar header cannot hold goes in an extended header. */
	if (write_extended) {
		skipped = 0;
		error = build_member_records(&records, stored_name, link_target, status, (uint64_t)size, &skipped);
		if (error != 0) {
			warn_path("write archive member", stored_name);
			goto failed;
		}
		if (skipped)
			goto failed;
	}

	/* Handles a failed fill header operation. */
	clip_header_numbers = write_extended;
	error = fill_header(&header, name_in_header, status, type, link_in_header, size);
	clip_header_numbers = 0;
	if (error != 0) {
		warn_path("archive name", stored_name);
		goto failed;
	}

	/* The extended header comes before the member it is for. */
	if (records.length != 0) {
		error = write_extended_header('x', stored_name, status, &records);
		if (error != 0) {
			warn_path("write archive member", stored_name);
			goto failed;
		}
	}

	/* Handles a failed write all operation. */
	if (write_all(archive_file, &header, sizeof(header)) != 0 ||
	    (input != NULL &&
	     copy_file_contents(input, stored_name, (uint64_t)size) != 0) ||
	    pad_output((uint64_t)size) != 0) {
		warn_path("write archive member", stored_name);
		goto failed;
	}
	free_record_buffer(&records);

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

failed:
	/* Failed, and reported: gives back what the member held. */
	free_record_buffer(&records);
	if (input != NULL)
		fclose(input);
	return -1;
}

/*
 * Writes one member of a cpio archive, opening the file of a regular one,
 * and does what follows a member: puts the access time back with -t and
 * names the member with -v.  Returns 0, or -1 when the member is not
 * written.
 */
static int
write_cpio_member(
	const char *filesystem_name,
	const char *stored_name,
	const struct stat *status,
	char type,
	const char *link_target,
	off_t size)
{
	FILE *input;
	int error;

	input = NULL;

	/* A regular file's contents are read from the file. */
	if (type == '0') {
		input = fopen(filesystem_name, "rb");
		if (input == NULL) {
			warn_path("open", filesystem_name);
			return -1;
		}
	}

	/* Writes the header, the name and the contents. */
	error = cpio_write_member(stored_name, status, type, link_target, input, (uint64_t)size);
	if (error != 0) {
		/* A file that cannot be given a header was reported there; a write error is reported here. */
		if (error < 0)
			warn_path("write archive member", stored_name);
		if (input != NULL)
			fclose(input);
		return -1;
	}

	/* With -t, reading the file does not leave a mark on its access time. */
	if (input != NULL && restore_access_time)
		restore_file_access_time(input, status);

	/* Handles a failed fclose operation. */
	if (input != NULL && fclose(input) != 0)
		warn_path("close", filesystem_name);

	/* Names the member on -v. */
	if (verbose)
		fprintf(verbose_stream, "%s\n", stored_name);

	/* Reports successful completion. */
	return 0;
}

/*
 * Tells whether a name fits the name and prefix fields of a ustar header.
 */
static int
name_fits_header(
	const char *name)
{
	struct tar_header scratch;
	int error;

	/* The split into prefix and name is made on a header nothing else reads. */
	memset(&scratch, 0, sizeof(scratch));
	error = split_header_name(&scratch, name);
	if (error != 0)
		return 0;

	/* Succeeded: the name fits. */
	return 1;
}

/* Tells whether a name has a byte outside the ASCII characters. */
static int
has_high_byte(
	const char *name)
{
	const unsigned char *cursor;

	/* Looks at each byte of the name. */
	for (cursor = (const unsigned char *)name; *cursor != '\0'; cursor++) {
		if (*cursor >= 0x80U)
			return 1;
	}

	/* Succeeded: the name is ASCII. */
	return 0;
}

/*
 * Writes a time as an extended header holds it: the seconds since the
 * Epoch, then a point and the fraction of a second without its trailing
 * zeros when there is one.
 */
static void
format_time_value(
	char *text,
	size_t size,
	time_t seconds,
	long nanoseconds)
{
	size_t length;

	/* A whole number of seconds, or a time before the Epoch, has no fraction. */
	if (nanoseconds == 0 || seconds < 0) {
		(void)snprintf(text, size, "%lld", (long long)seconds);
		return;
	}

	/* The fraction has nine digits, of which the zeros at the end are not kept. */
	(void)snprintf(text, size, "%lld.%09ld", (long long)seconds, nanoseconds);
	length = strlen(text);
	while (length > 0 && text[length - 1] == '0') {
		text[length - 1] = '\0';
		length--;
	}
}

/*
 * Collects the extended header records a member needs: the -o keyword:=value
 * records, then the name, the link name, the size, the owner IDs and the
 * modification time when the ustar header cannot hold them, then the times
 * -o times asks for.  Sets *skipped when the member is left out because
 * a name cannot be encoded and -o invalid= says to bypass it.  Returns 0,
 * or -1 when memory ran out.
 */
static int
build_member_records(
	struct record_buffer *buffer,
	const char *stored_name,
	const char *link_target,
	const struct stat *status,
	uint64_t size,
	int *skipped)
{
	const struct keyword_record *entry;
	char value[64];
	int need_path;
	int need_link;
	int binary;
	int untranslatable;
	int error;

	/* The records -o keyword:=value gives, for every file; the owner fields are in the header. */
	for (entry = pax_options.forced_records; entry != NULL; entry = entry->next) {
		if (is_owner_keyword(entry->keyword))
			continue;
		error = append_record(buffer, entry->keyword, entry->value, entry->value_length);
		if (error != 0)
			return -1;
	}

	/* A name that does not fit the header, or is not ASCII, is held whole by a path record. */
	need_path = !name_fits_header(stored_name) || has_high_byte(stored_name);
	need_link = 0;
	if (link_target != NULL)
		need_link = strlen(link_target) > sizeof(((struct tar_header *)0)->linkname) || has_high_byte(link_target);

	/* A name that is not UTF-8 cannot be held in a record: -o invalid= says what to do. */
	binary = 0;
	untranslatable = !name_is_translatable(stored_name);
	if (link_target != NULL && !name_is_translatable(link_target))
		untranslatable = 1;
	if (untranslatable) {
		if (pax_options.invalid_action == INVALID_BYPASS) {
			fprintf(stderr, "%s: %s: name cannot be encoded in UTF-8, left out\n", program_name, stored_name);
			exit_status = 1;
			*skipped = 1;
			return 0;
		}
		if (pax_options.invalid_action == INVALID_BINARY)
			binary = 1;
	}
	if (binary) {
		error = append_record(buffer, "hdrcharset", "BINARY", 6);
		if (error != 0)
			return -1;
	}
	if (need_path) {
		error = append_record(buffer, "path", stored_name, strlen(stored_name));
		if (error != 0)
			return -1;
	}
	if (need_link) {
		error = append_record(buffer, "linkpath", link_target, strlen(link_target));
		if (error != 0)
			return -1;
	}

	/* A size, an owner ID or a time past what the octal fields hold. */
	if (size > USTAR_SIZE_MAX) {
		(void)snprintf(value, sizeof(value), "%llu", (unsigned long long)size);
		error = append_record(buffer, "size", value, strlen(value));
		if (error != 0)
			return -1;
	}
	if (!owner_override.have_uid && (uint64_t)status->st_uid > USTAR_ID_MAX) {
		(void)snprintf(value, sizeof(value), "%llu", (unsigned long long)status->st_uid);
		error = append_record(buffer, "uid", value, strlen(value));
		if (error != 0)
			return -1;
	}
	if (!owner_override.have_gid && (uint64_t)status->st_gid > USTAR_ID_MAX) {
		(void)snprintf(value, sizeof(value), "%llu", (unsigned long long)status->st_gid);
		error = append_record(buffer, "gid", value, strlen(value));
		if (error != 0)
			return -1;
	}

	/* The times: both with -o times, else the modification time when the octal field cannot hold it. */
	if (pax_options.record_times) {
		format_time_value(value, sizeof(value), status->st_atim.tv_sec, status->st_atim.tv_nsec);
		error = append_record(buffer, "atime", value, strlen(value));
		if (error != 0)
			return -1;
		format_time_value(value, sizeof(value), status->st_mtim.tv_sec, status->st_mtim.tv_nsec);
		error = append_record(buffer, "mtime", value, strlen(value));
		if (error != 0)
			return -1;
	} else {
		if (status->st_mtime < 0 || (uint64_t)status->st_mtime > USTAR_SIZE_MAX) {
			format_time_value(value, sizeof(value), status->st_mtim.tv_sec, status->st_mtim.tv_nsec);
			error = append_record(buffer, "mtime", value, strlen(value));
			if (error != 0)
				return -1;
		}
		if (write_access_times) {
			(void)snprintf(value, sizeof(value), "%lld", (long long)status->st_atime);
			error = append_record(buffer, "atime", value, strlen(value));
			if (error != 0)
				return -1;
		}
	}

	/* Succeeded: the records are collected. */
	return 0;
}

/*
 * Writes an extended header of a type (x for one file, g for the files that
 * follow): its ustar header, named from -o exthdr.name or globexthdr.name,
 * then the records and their padding.
 */
static int
write_extended_header(
	char type,
	const char *path,
	const struct stat *status,
	const struct record_buffer *records)
{
	struct tar_header header;
	char name_field[sizeof(header.name) + 1];
	char *name;
	const char *name_in_header;
	const char *format;
	int error;

	/* The name of the header: the one -o gave, else the standard's default. */
	if (type == 'x') {
		format = pax_options.exthdr_name;
		if (format == NULL)
			format = "%d/PaxHeaders.%p/%f";
		name = expand_header_name(format, 0, 0, path);
	} else {
		name = expand_header_name(path, 1, global_header_count, "");
	}
	if (name == NULL)
		return -1;

	/* A name too long for the header is cut, as the header is for readers that know nothing of it. */
	name_in_header = name;
	if (!name_fits_header(name)) {
		memcpy(name_field, name, sizeof(header.name));
		name_field[sizeof(header.name)] = '\0';
		name_in_header = name_field;
	}

	/* Fills the header; the numbers its fields cannot hold are not meaningful here. */
	clip_header_numbers = 1;
	error = fill_header(&header, name_in_header, status, type, NULL, (off_t)records->length);
	clip_header_numbers = 0;
	free(name);
	if (error != 0)
		return -1;

	/* The header, the records and their padding. */
	error = write_all(archive_file, &header, sizeof(header));
	if (error != 0)
		return -1;
	error = write_all(archive_file, records->data, records->length);
	if (error != 0)
		return -1;
	error = pad_output((uint64_t)records->length);
	if (error != 0)
		return -1;

	/* Succeeded: the next header is the member's. */
	return 0;
}

/*
 * Writes the global extended header that holds the -o keyword=value records,
 * when there are any, ahead of the members.  Returns 0, or -1.
 */
static int
write_global_header(
	void)
{
	struct record_buffer buffer;
	const struct keyword_record *entry;
	struct stat status;
	const char *directory;
	char *format;
	size_t length;
	size_t index;
	size_t used;
	int error;

	/* Only the pax format has a global header. */
	if (!write_extended)
		return 0;
	memset(&buffer, 0, sizeof(buffer));

	/* The records of -o keyword=value; the owner fields are in the headers. */
	for (entry = pax_options.global_records; entry != NULL; entry = entry->next) {
		if (is_owner_keyword(entry->keyword))
			continue;
		error = append_record(&buffer, entry->keyword, entry->value, entry->value_length);
		if (error != 0) {
			free_record_buffer(&buffer);
			return -1;
		}
	}

	/* With no record there is no header. */
	if (buffer.length == 0)
		return 0;
	global_header_count++;

	/* The name: the one -o gave, else a file in the temporary directory, with a % of the path made literal. */
	if (pax_options.globexthdr_name != NULL) {
		format = strdup(pax_options.globexthdr_name);
	} else {
		directory = getenv("TMPDIR");
		if (directory == NULL || directory[0] == '\0')
			directory = "/tmp";
		length = strlen(directory);
		format = malloc(2 * length + sizeof("/GlobalHead.%p.%n"));
		if (format != NULL) {
			used = 0;
			for (index = 0; index < length; index++) {
				if (directory[index] == '%')
					format[used++] = '%';
				format[used++] = directory[index];
			}
			strcpy(format + used, "/GlobalHead.%p.%n");
		}
	}
	if (format == NULL) {
		free_record_buffer(&buffer);
		return -1;
	}

	/* The header describes a plain file of the process's owner, with no time. */
	memset(&status, 0, sizeof(status));
	status.st_mode = S_IFREG | 0644;
	status.st_uid = getuid();
	status.st_gid = getgid();
	error = write_extended_header('g', format, &status, &buffer);
	free(format);
	free_record_buffer(&buffer);
	return error;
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
	size_t list;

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

	/* Puts the record at the head of its list. */
	list = name_list(member, strlen(member));
	entry->through_link = through_link;
	entry->next = copy_sources[list];
	copy_sources[list] = entry;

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
	size_t list;
	int different;
	int flags;
	int error;

	/* Only a copy with -l, which knows where it began, links. */
	if (!link_on_copy || copy_source_directory < 0)
		return 0;

	/* Finds the source the member came from. */
	list = name_list(member, strlen(member));
	for (entry = copy_sources[list]; entry != NULL; entry = entry->next) {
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
	size_t list;

	/* Releases each record of each list. */
	for (list = 0; list < RECORD_LISTS; list++) {
		while (copy_sources[list] != NULL) {
			entry = copy_sources[list];
			copy_sources[list] = entry->next;
			free(entry->member);
			free(entry->source);
			free(entry);
		}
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
	size_t list;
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
	int untranslatable;
	int error;

	/* A cpio archive is read by its own reader. */
	if (cpio_format)
		return load_cpio_times();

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
		untranslatable = 0;
		error = take_extension(&extension, header, &raw_name, &linkname, &size, &mtime, &atime, &untranslatable);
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
		list = name_list(entry->name, strlen(entry->name));
		entry->next = archived_times[list];
		archived_times[list] = entry;

		/* Passes over the member's body. */
		error = skip_payload(size);
		if (error != 0)
			return -1;
	}
}

/*
 * Reads the members of the cpio archive being appended to, as
 * load_archived_times does the members of a tar one, up to its trailer.
 * Returns 0, or -1 when the archive cannot be read as far as its trailer.
 */
static int
load_cpio_times(
	void)
{
	struct cpio_member member;
	struct archived_time *entry;
	size_t list;
	int result;
	int error;

	/* Reads the members up to the trailer. */
	cpio_reset();
	for (;;) {
		result = cpio_read_member(NULL, &member);
		if (result < 0)
			return -1;

		/* The trailer is where the new members begin. */
		if (result == 0) {
			cpio_reset();
			return 0;
		}

		/* Allocates the record of the member's name and time. */
		entry = malloc(sizeof(*entry));
		if (entry == NULL) {
			free(member.name);
			free(member.linkname);
			return -1;
		}

		/* Keeps the member's name and time. */
		entry->name = member.name;
		entry->modification = member.mtime;
		list = name_list(entry->name, strlen(entry->name));
		entry->next = archived_times[list];
		archived_times[list] = entry;
		free(member.linkname);

		/* Passes over the member's contents. */
		error = skip_payload(member.size);
		if (error != 0)
			return -1;
	}
}

/*
 * Tells whether an archive opened for update is in a format other than the
 * one being written, which it cannot be appended to.  Returns 1 when it is,
 * and 0 when it is not or when it cannot be told (the append then fails on
 * its own account).  The file is left at its start.
 */
static int
archive_format_differs(
	FILE *file,
	int want_cpio)
{
	unsigned char bytes[CPIO_HEADER_SIZE];
	int result;
	int is_cpio;
	int error;

	/* The first bytes of the archive. */
	result = read_all(file, bytes, sizeof(bytes));
	error = fseeko(file, 0, SEEK_SET);
	if (result != 1 || error != 0)
		return 0;

	/* A cpio header or not. */
	is_cpio = cpio_header_is_valid(bytes);
	if (is_cpio != want_cpio)
		return 1;

	/* Succeeded: the formats agree. */
	return 0;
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
	size_t list;
	int different;
	int found;

	/* A member of the name that is not older than the file keeps the file out. */
	found = 0;
	list = name_list(name, strlen(name));
	for (entry = archived_times[list]; entry != NULL; entry = entry->next) {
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
	for (entry = links[status->st_ino % RECORD_LISTS]; entry != NULL; entry = entry->next) {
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
	uint64_t size_field;
	uint64_t mtime_field;

	memset(header, 0, sizeof(*header));

	/* The owner and group IDs, the file's own unless -o replaced them. */
	owner_id = (uint64_t)status->st_uid;
	if (owner_override.have_uid)
		owner_id = owner_override.uid;
	group_id = (uint64_t)status->st_gid;
	if (owner_override.have_gid)
		group_id = owner_override.gid;

	/*
	 * A number the field cannot hold is left zero when an extended header
	 * record carries it, which the reader takes in its place.
	 */
	size_field = (uint64_t)size;
	mtime_field = (uint64_t)status->st_mtime;
	if (clip_header_numbers) {
		if (owner_id > USTAR_ID_MAX)
			owner_id = 0;
		if (group_id > USTAR_ID_MAX)
			group_id = 0;
		if (size_field > USTAR_SIZE_MAX)
			size_field = 0;
		if (status->st_mtime < 0 || mtime_field > USTAR_SIZE_MAX)
			mtime_field = 0;
	}

	/* Handles a failed split header name operation. */
	if (split_header_name(header, name) != 0 ||
	    format_octal(header->mode, sizeof(header->mode),
			 status->st_mode & 07777) ||
	    format_octal(header->uid, sizeof(header->uid), owner_id) ||
	    format_octal(header->gid, sizeof(header->gid), group_id) ||
	    format_octal(header->size, sizeof(header->size), size_field) ||
	    format_octal(header->mtime, sizeof(header->mtime), mtime_field))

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
int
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
int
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

/*
 * Writes the contents of a file that is archived with the size its header
 * tells.  When the file ends before that (it was cut short in the meantime)
 * or cannot be read, that is reported, and zeros stand for the rest: the next
 * member has to begin where the header says.  Returns 0, or -1 when the
 * archive cannot be written.
 */
int
copy_file_contents(
	FILE *input,
	const char *name,
	uint64_t length)
{
	unsigned char buffer[16384];
	size_t wanted;
	size_t count;
	int cut_short;
	int failed;
	int error;

	/* Each piece, of the file as long as it has any. */
	cut_short = 0;
	while (length != 0) {
		wanted = sizeof(buffer);
		if (length < wanted)
			wanted = (size_t)length;
		count = 0;
		if (!cut_short)
			count = fread(buffer, 1, wanted, input);

		/* The first piece that is not whole tells that the file is not. */
		if (count < wanted && !cut_short) {
			failed = ferror(input);
			if (failed) {
				warn_path("read", name);
			} else {
				fprintf(stderr, "%s: %s: the file shrank by %llu bytes, which are zeros in the archive\n",
					program_name, name, (unsigned long long)(length - count));
				exit_status = 1;
			}
			cut_short = 1;
		}

		/* Zeros take the place of what is missing. */
		memset(buffer + count, 0, wanted - count);
		error = write_all(archive_file, buffer, wanted);
		if (error != 0)
			return -1;
		length -= wanted;
	}

	/* Succeeded: the archive has as many bytes as the header tells. */
	return 0;
}

/* Supports the read all operation. */
int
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

		/* What comes from the archive is counted, for the end of the member read. */
		if (file == archive_file)
			archive_bytes_read += (uint64_t)count;
		cursor += count;
		length -= count;
	}

	/* Reports operation failure. */
	return 1;
}

/*
 * Tells how many bytes of padding follow a member's contents: a tar member
 * is filled out to a whole block, a cpio member is followed by the next
 * header at once.
 */
static uint64_t
payload_padding(
	uint64_t length)
{
	/* A cpio archive has no padding. */
	if (cpio_format)
		return 0;

	/* The rest of the block. */
	return (BLOCK_SIZE - length % BLOCK_SIZE) % BLOCK_SIZE;
}

/* Supports the pad output operation. */
static int
pad_output(
	uint64_t length)
{
	int function_result;
	static const unsigned char zeros[BLOCK_SIZE];
	size_t padding;

	padding = (size_t)payload_padding(length);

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
	entry->next = links[status->st_ino % RECORD_LISTS];
	links[status->st_ino % RECORD_LISTS] = entry;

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

	/* Writes the trailer member of a cpio archive, or the two zero blocks that end a tar one. */
	if (cpio_format)
		error = cpio_write_trailer();
	else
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
 * patterns (every member when there is none).  Returns 0, 1 after a message
 * for each pattern that matched no member, or -1 when the archive could not
 * be read to its end.
 */
int
read_archive(
	int extract,
	char **patterns,
	int pattern_count)
{
	size_t length;
	int result;
	int index;
	int error;

	/* The umask applies to the mode bits of a member that does not keep them. */
	creation_mask = umask(0);
	(void)umask(creation_mask);

	/* Each pattern remembers what it has matched. */
	pattern_marks = NULL;
	if (pattern_count > 0) {
		pattern_marks = calloc((size_t)pattern_count, 1);
		if (pattern_marks == NULL)
			return -1;
	}

	/* A slash after the name of a directory changes nothing. */
	for (index = 0; index < pattern_count; index++) {
		length = strlen(patterns[index]);
		while (length > 1U && patterns[index][length - 1U] == '/')
			patterns[index][--length] = '\0';
	}

	/* Sorts out the patterns that can be looked up from those that must be matched. */
	error = index_patterns(patterns, pattern_count);
	if (error != 0) {
		free(pattern_marks);
		pattern_marks = NULL;
		return -1;
	}

	/*
	 * Reads the members, then gives the directories their metadata, which
	 * the members created in them would otherwise have changed.
	 */
	free_records(&archive_global_records);
	result = read_members(extract, patterns, pattern_count);
	apply_deferred_directories();

	/*
	 * Names each pattern that nothing in the archive matched, once all of it
	 * was read.  Under -c such a pattern leaves nothing out, as was asked.
	 */
	for (index = 0; index < pattern_count && result >= 0 && !select_inverted; index++) {
		if ((pattern_marks[index] & PATTERN_MATCHED) == 0) {
			fprintf(stderr, "%s: %s: Not found in archive\n", program_name, patterns[index]);
			result = 1;
		}
	}

	/* What the archive left behind is no longer needed. */
	free(pattern_marks);
	pattern_marks = NULL;
	free(literal_patterns);
	literal_patterns = NULL;
	literal_count = 0;
	free(special_patterns);
	special_patterns = NULL;
	special_count = 0;
	free_records(&archive_global_records);
	free_records(&current_records);
	return result;
}

/*
 * Reads the header of the next member into a block, in the form of a ustar
 * header.  The first call looks at the first bytes to tell a cpio archive
 * from a tar one.  A cpio member is read here and made into a ustar header
 * (its name and link target are left in the member); a tar header is the
 * block as it lies in the archive.  Returns 1 for a header, 0 at the end of
 * the file, -1 on a read error, or 2 at the trailer of a cpio archive.
 */
static int
next_header(
	unsigned char *block,
	struct cpio_member *member,
	int *first)
{
	int result;

	/* A tar archive after its first block is read a block at a time. */
	if (!*first && !cpio_format) {
		result = read_all(archive_file, block, BLOCK_SIZE);
		return result;
	}

	/* The first 76 bytes tell what the archive is. */
	if (*first) {
		*first = 0;
		result = read_all(archive_file, block, CPIO_HEADER_SIZE);
		if (result != 1)
			return result;
		if (!cpio_header_is_valid(block)) {
			/* A tar archive: the rest of its first block. */
			result = read_all(archive_file, block + CPIO_HEADER_SIZE, BLOCK_SIZE - CPIO_HEADER_SIZE);
			return result;
		}

		/* A cpio archive: this is its first header. */
		cpio_format = 1;
		result = cpio_read_member(block, member);
	} else {
		result = cpio_read_member(NULL, member);
	}

	/* The trailer, or a member that could not be read. */
	if (result == 0)
		return 2;
	if (result < 0)
		return -1;

	/* The member's numbers go into the ustar header the reader looks at. */
	fill_cpio_header((struct tar_header *)block, member);

	/* Succeeded: the block holds a header. */
	return 1;
}

/*
 * Makes the ustar header of a cpio member: its type, mode, owner, size and
 * time, as octal text with the checksum.  The name and the link target do
 * not go in; they are longer than its fields, and are kept in the member.
 */
static void
fill_cpio_header(
	struct tar_header *header,
	const struct cpio_member *member)
{
	unsigned checksum;

	/* Starts from an empty header. */
	memset(header, 0, sizeof(*header));

	/* The numbers all fit: a mode of 12 bits, an owner of 18, a size and a time of 33. */
	(void)format_octal(header->mode, sizeof(header->mode), member->mode);
	(void)format_octal(header->uid, sizeof(header->uid), member->uid);
	(void)format_octal(header->gid, sizeof(header->gid), member->gid);
	(void)format_octal(header->size, sizeof(header->size), member->size);
	(void)format_octal(header->mtime, sizeof(header->mtime), member->mtime);
	header->type = member->type;
	memcpy(header->magic, "ustar", 5);
	memcpy(header->version, "00", 2);

	/* The checksum covers every field set above. */
	checksum = header_checksum(header);
	(void)snprintf(header->checksum, sizeof(header->checksum), "%06o", checksum);
	header->checksum[6] = '\0';
	header->checksum[7] = ' ';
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
	char *name;
	char *linkname;
	int selected;
	int newer;
	int exists;
	char *renamed;
	char *replaced;
	int untranslatable;
	struct list_member information;
	int regular;
	int skip;
	int safe;
	int result;
	int error;
	int found;
	unsigned char block[BLOCK_SIZE];
	int saw_zero;
	int first_header;
	struct cpio_member cpio_member;

	/* No extension header has been read yet. */
	memset(&extension, 0, sizeof(extension));

	/* The format of the archive is found from its first header. */
	first_header = 1;
	cpio_format = 0;
	cpio_reset();

	/* Reads one header block per member until the end of the archive. */
	saw_zero = 0;
	for (;;) {
		header = (struct tar_header *)block;
		result = next_header(block, &cpio_member, &first_header);

		/* The trailer member ends a cpio archive. */
		if (result == 2) {
			clear_extension(&extension);
			return 0;
		}

		/* A cpio member's name and link target are taken as a long name and link name would be. */
		if (result == 1 && cpio_format) {
			extension.path = cpio_member.name;
			extension.linkpath = cpio_member.linkname;
		}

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
		untranslatable = 0;
		error = take_extension(&extension, header, &name, &linkname,
				       &size, &mtime, &atime, &untranslatable);
		if (error != 0)
			return -1;

		/* The owner the extended header records name replaces the owner of the header. */
		overlay_owner_records(header);

		/* A pattern the member matches is not missing, whatever happens to the member. */
		found = note_matches(name, patterns);

		/*
		 * Selects the member by the name the archive holds: by the patterns as
		 * -c and -n bend them, and with -u only when it is newer than the file
		 * it would replace.
		 */
		selected = 0;
		newer = 1;
		if (update_only && extract)
			newer = member_is_newer(name, mtime);

		/* A member that -u leaves out is not offered to the patterns. */
		if (newer)
			selected = select_member(name, patterns, pattern_count, found);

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
		 * With -s the replacements change the name of a selected member, and
		 * the name of the member a hard link names; a member left with no name
		 * is passed over.
		 */
		if (name != NULL && selected && substitutions != NULL && !skip_substitutions) {
			replaced = transform_name(name);
			free(name);
			name = replaced;
			if (name == NULL) {
				free(linkname);
				return -1;
			}
			if (name[0] == '\0')
				selected = 0;
			if (selected && (header->type == '1' || header->type == '2')) {
				if (header->type == '1')
					replaced = transform_target(linkname);
				else
					replaced = transform_link(linkname);
				free(linkname);
				linkname = replaced;
				if (linkname == NULL) {
					free(name);
					return -1;
				}
			}
		}

		/* Decides whether the member is extracted or only passed over. */
		skip = 0;
		if (name == NULL) {
			/* A member whose whole name was dropped is passed over. */
			skip = 1;
		} else if (!extract) {
			/* Lists a selected member instead of extracting it: by the format of -o listopt, at length for -v, or by name. */
			if (selected && pax_options.listopt != NULL) {
				information.header = header;
				information.records = current_records;
				information.name = name;
				information.linkname = linkname;
				information.size = size;
				information.mode = mode;
				information.mtime = mtime;
				error = listopt_render(pax_options.listopt, &information, stdout);
				if (error != 0)
					exit_status = 1;
				fputc('\n', stdout);
			} else if (selected && list_long)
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

		/*
		 * A name an extended header gave that cannot be translated is dealt
		 * with as -o invalid= says: left out, or asked for again, or used as
		 * it is.
		 */
		if (extract && selected && !skip && untranslatable && !name_is_translatable(name)) {
			if (pax_options.invalid_action == INVALID_BYPASS) {
				fprintf(stderr, "%s: %s: name cannot be translated, left out\n", program_name, name);
				exit_status = 1;
				skip = 1;
			} else if (pax_options.invalid_action == INVALID_RENAME) {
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
	uint64_t member_end;
	int error;
	int linked;
	int ended;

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

		/*
		 * Extracts the file from the archive.  One that cannot be is
		 * reported, but not when the archive ends in it: there is no error
		 * number for that, and the caller tells of the archive.
		 */
		member_end = archive_bytes_read + size + payload_padding(size);
		error = extract_regular(name, size, metadata);
		ended = feof(archive_file);
		if (error != 0 && !ended)
			warn_path("extract", name);

		/* Passes over the padding, and what is left of the body of a file that failed. */
		error = skip_to(member_end);
		if (error != 0)
			return -1;

		/* Succeeded: the archive stands at the next member. */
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

/* Tells which of the lists of records a name of a length belongs to. */
static size_t
name_list(
	const char *name,
	size_t length)
{
	size_t index;
	unsigned hash;

	/* Every byte of the name counts. */
	hash = 0;
	for (index = 0; index < length; index++)
		hash = hash * 31U + (unsigned char)name[index];

	/* Reports the list of that number. */
	return hash % RECORD_LISTS;
}

/*
 * Remembers a directory whose metadata is applied after the last member.  One
 * that the archive has again keeps its place, with the metadata it has last.
 */
static void
defer_directory(
	const char *name,
	const struct member_metadata *metadata)
{
	struct deferred_directory *entry;
	struct deferred_directory **list;
	size_t length;
	int different;

	/* The name without a ./ before it or a slash after it, and the list it belongs to. */
	name = portable_name(name);
	length = strlen(name);
	while (length > 1 && name[length - 1] == '/')
		length--;
	list = &deferred_by_hash[name_list(name, length)];

	/* A directory that is there again gets the later metadata. */
	for (entry = *list; entry != NULL; entry = entry->next_of_hash) {
		different = strncmp(entry->name, name, length);
		if (different == 0 && entry->name[length] == '\0') {
			entry->metadata = *metadata;
			return;
		}
	}

	/* The entry, with its own copy of the name. */
	entry = malloc(sizeof(*entry));
	if (entry == NULL) {
		warn_path("mkdir", name);
		return;
	}

	/* The name, which the archive's buffers do not keep. */
	entry->name = strndup(name, length);
	if (entry->name == NULL) {
		free(entry);
		warn_path("mkdir", name);
		return;
	}

	/* The newest first, so that a directory is done before its parent. */
	entry->metadata = *metadata;
	entry->next = deferred_directories;
	deferred_directories = entry;
	entry->next_of_hash = *list;
	*list = entry;
}

/*
 * Gives each directory extracted its metadata, now that no member will be
 * created in it.  A name that is no longer a directory (a later member
 * replaced it), or that a link leads to by now, is left alone without a word:
 * what is there is not what was extracted, and may be outside the destination.
 */
static void
apply_deferred_directories(
	void)
{
	struct deferred_directory *entry;
	struct stat status;
	int is_directory;
	int error;

	/* No more members come, so none is looked for. */
	memset(deferred_by_hash, 0, sizeof(deferred_by_hash));

	/* Each directory, the last extracted first. */
	while (deferred_directories != NULL) {
		entry = deferred_directories;
		deferred_directories = entry->next;
		error = check_parents(entry->name, 0);
		if (error == 0)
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
 * its target must stay inside the destination, and is not looked for through
 * a link either; a target that is itself a symbolic link is linked as one.
 */
static void
extract_link(
	const char *name,
	const char *linkname,
	int symbolic,
	const struct member_metadata *metadata)
{
	struct stat target;
	const char *operation;
	int safe;
	int linked;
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

	/* Looks for the target first, and not through a link, so that a wrong one costs no file. */
	if (!symbolic) {
		error = check_parents(linkname, 0);
		if (error == 0)
			error = lstat(linkname, &target);
		if (error != 0) {
			warn_path(operation, name);
			return;
		}
	}

	/* Makes the directories above the link. */
	error = make_parents(name);
	if (error != 0) {
		warn_path(operation, name);
		return;
	}

	/* A hard link that is there already stays: making room for it would take its file away. */
	if (!symbolic) {
		linked = same_file(linkname, name);
		if (linked)
			return;

		/* A directory has only the one name, so nothing makes way for another. */
		if (S_ISDIR(target.st_mode)) {
			errno = EPERM;
			warn_path(operation, name);
			return;
		}
	}

	/* Makes room for the link. */
	error = remove_existing(name, 0);
	if (error != 0) {
		warn_path(operation, name);
		return;
	}

	/* Makes the link of the requested kind; a hard link has its target's metadata. */
	if (symbolic) {
		error = symlink(linkname, name);
	} else {
		error = linkat(AT_FDCWD, linkname, AT_FDCWD, name, 0);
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

/* Tells whether two names are of one file, a symbolic link itself counting. */
static int
same_file(
	const char *first,
	const char *second)
{
	struct stat first_status;
	struct stat second_status;
	int error;

	/* A name of nothing is not a name of the other's file. */
	error = lstat(first, &first_status);
	if (error != 0)
		return 0;
	error = lstat(second, &second_status);
	if (error != 0)
		return 0;

	/* A file is known by its device and its number there. */
	if (first_status.st_dev != second_status.st_dev)
		return 0;
	if (first_status.st_ino != second_status.st_ino)
		return 0;

	/* Succeeded: the names are of one file. */
	return 1;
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
	 * A global header (g) sets values for the members after it, until
	 * another global header gives the same keyword a new one.
	 */
	if (type == 'g') {
		error = parse_extension_records(body, length, &archive_global_records);
		free(body);
		if (error != 0) {
			fprintf(stderr, "%s: corrupt extended header\n", program_name);
			return -1;
		}

		/* Succeeded: the records hold for the members that follow. */
		return 0;
	}

	/* A pax extended header (x) is a list of records for the next member. */
	error = parse_extension_records(body, length, &extension->records);
	free(body);
	if (error != 0) {
		fprintf(stderr, "%s: corrupt extended header\n", program_name);
		return -1;
	}

	/* Succeeded: the records are pending for the next member. */
	return 0;
}

/* Keeps every "length key=value" record of a pax extended header. */
static int
parse_extension_records(
	const char *records,
	size_t length,
	struct keyword_record **target)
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

		/* Keeps the record, unless -o delete= removes its keyword. */
		error = store_extension_record(key, key_length, value,
					       value_length, target);
		if (error != 0)
			return -1;
		offset += record_length;
	}

	/* Succeeded: every record was well formed. */
	return 0;
}

/*
 * Keeps one extended header record under its keyword in a list, a later
 * record replacing an earlier one of the same keyword.  A keyword that -o
 * delete= matches is not kept.  Returns 0, or -1 when memory ran out.
 */
static int
store_extension_record(
	const char *key,
	size_t key_length,
	const char *value,
	size_t value_length,
	struct keyword_record **target)
{
	char *keyword;
	int removed;
	int error;

	/* The keyword as a string. */
	keyword = malloc(key_length + 1);
	if (keyword == NULL)
		return -1;
	memcpy(keyword, key, key_length);
	keyword[key_length] = '\0';

	/* A keyword that -o delete= matches is ignored. */
	removed = keyword_is_deleted(keyword);
	if (removed) {
		free(keyword);
		return 0;
	}

	/* Keeps the value under it. */
	error = set_record(target, keyword, value, value_length);
	free(keyword);
	return error;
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
 * Merges the records in effect for a member into one list, in the order
 * the standard gives them precedence: those of the global headers, then
 * -o keyword=value, then the member's own extended header, and last -o
 * keyword:=value, which overrides all of them.  A keyword -o delete=
 * matches is left out.  Returns 0, or -1 when memory ran out.
 */
static int
merge_records(
	const struct extension *extension,
	struct keyword_record **merged)
{
	const struct keyword_record *layers[4];
	const struct keyword_record *entry;
	int index;
	int removed;
	int error;

	/* From the weakest layer to the strongest. */
	layers[0] = archive_global_records;
	layers[1] = pax_options.global_records;
	layers[2] = extension->records;
	layers[3] = pax_options.forced_records;

	/* Each layer's records replace those of the layers before it. */
	for (index = 0; index < 4; index++) {
		for (entry = layers[index]; entry != NULL; entry = entry->next) {
			removed = keyword_is_deleted(entry->keyword);
			if (removed)
				continue;
			error = set_record(merged, entry->keyword, entry->value, entry->value_length);
			if (error != 0)
				return -1;
		}
	}

	/* Succeeded: the records are merged. */
	return 0;
}

/*
 * Takes the member's name, link target, size and times from the records
 * in effect for it (which are kept as the records of the member read last),
 * else from the long name of GNU tar, else from the ustar header.  *atime
 * is left alone when no record holds an access time.  *untranslatable is
 * set when a name that came from a record is not well formed UTF-8.
 */
static int
take_extension(
	struct extension *extension,
	const struct tar_header *header,
	char **raw_name,
	char **linkname,
	uint64_t *size,
	uint64_t *mtime,
	uint64_t *atime,
	int *untranslatable)
{
	const struct keyword_record *record;
	uint64_t value;
	int error;

	/* The records in effect replace those of the member before. */
	free_records(&current_records);
	error = merge_records(extension, &current_records);
	if (error != 0) {
		clear_extension(extension);
		return -1;
	}

	/*
	 * A size record is the true length of a body the octal field cannot
	 * hold.  Without a length there could be of a file, the next member
	 * cannot be found; an empty record leaves the field in effect.
	 */
	record = find_record(current_records, "size");
	if (record != NULL && record->value_length != 0) {
		error = parse_decimal(record->value, record->value_length, &value);
		if (error != 0 || value > INT64_MAX) {
			fprintf(stderr, "%s: corrupt extended header\n", program_name);
			clear_extension(extension);
			return -1;
		}
		*size = value;
	}

	/* A path record replaces the ustar prefix and name, and the long name of GNU tar. */
	*raw_name = NULL;
	record = find_record(current_records, "path");
	if (record != NULL && record->value_length != 0) {
		*raw_name = strdup(record->value);
		if (!name_is_translatable(record->value))
			*untranslatable = 1;
	} else if (extension->path != NULL) {
		*raw_name = extension->path;
		extension->path = NULL;
	} else {
		*raw_name = archive_name(header);
	}

	/* A linkpath record replaces the ustar link name likewise. */
	*linkname = NULL;
	record = find_record(current_records, "linkpath");
	if (record != NULL && record->value_length != 0) {
		*linkname = strdup(record->value);
		if (!name_is_translatable(record->value))
			*untranslatable = 1;
	} else if (extension->linkpath != NULL) {
		*linkname = extension->linkpath;
		extension->linkpath = NULL;
	} else {
		*linkname = header_linkname(header);
	}

	/* A time record may carry a fraction; whole seconds are all this reader keeps. */
	record = find_record(current_records, "mtime");
	if (record != NULL) {
		error = parse_decimal(record->value, record->value_length, &value);
		if (error == 0)
			*mtime = value;
	}

	/* The access time is only in a record. */
	record = find_record(current_records, "atime");
	if (record != NULL) {
		error = parse_decimal(record->value, record->value_length, &value);
		if (error == 0)
			*atime = value;
	}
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
 * Puts the owner the records in effect name into the header of the member
 * read last, where the listing and the extraction look for it.  An empty
 * record deletes the field.  A name too long for the header field is cut.
 */
static void
overlay_owner_records(
	struct tar_header *header)
{
	const struct keyword_record *record;
	uint64_t id;
	size_t length;
	int error;

	/* The user name, which overrides the user ID too. */
	record = find_record(current_records, "uname");
	if (record != NULL) {
		length = record->value_length;
		if (length >= sizeof(header->uname))
			length = sizeof(header->uname) - 1;
		memset(header->uname, 0, sizeof(header->uname));
		memcpy(header->uname, record->value, length);
	}

	/* The group name likewise. */
	record = find_record(current_records, "gname");
	if (record != NULL) {
		length = record->value_length;
		if (length >= sizeof(header->gname))
			length = sizeof(header->gname) - 1;
		memset(header->gname, 0, sizeof(header->gname));
		memcpy(header->gname, record->value, length);
	}

	/* The user ID, when it fits the octal field the readers look at. */
	record = find_record(current_records, "uid");
	if (record != NULL) {
		error = parse_decimal(record->value, record->value_length, &id);
		if (error == 0)
			(void)format_octal(header->uid, sizeof(header->uid), id);
	}

	/* The group ID likewise. */
	record = find_record(current_records, "gid");
	if (record != NULL) {
		error = parse_decimal(record->value, record->value_length, &id);
		if (error == 0)
			(void)format_octal(header->gid, sizeof(header->gid), id);
	}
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
	free_records(&extension->records);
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

/*
 * Changes a member's name or a file's name by the -s replacements, in the
 * order they were given: the first that matches decides it.  A replacement
 * that ends in p reports the change on standard error.  Returns the name in
 * memory the caller frees, which is the name itself when nothing matches,
 * or NULL when memory ran out.
 */
static char *
transform_name(
	const char *name)
{
	char *result;

	/* The names of members and files are what every replacement may change. */
	result = apply_substitutions(name, 0, 1);
	return result;
}

/*
 * Changes what a symbolic link holds by the -s replacements that end in S.
 * Returns the contents in memory the caller frees, or NULL when memory ran
 * out.
 */
static char *
transform_link(
	const char *name)
{
	char *result;

	/* Only the replacements that were asked to reach symbolic links apply. */
	result = apply_substitutions(name, 1, 0);
	return result;
}

/*
 * Changes the name a hard link names, which is the name of another member,
 * as the name of that member was changed.  Returns it in memory the caller
 * frees, or NULL when memory ran out.
 */
static char *
transform_target(
	const char *name)
{
	char *result;

	/* The change is the one the member's name had, and is not reported again. */
	result = apply_substitutions(name, 0, 0);
	return result;
}

/*
 * Applies the -s replacements to a name: with links_only the ones that
 * reach symbolic links, and with report each replacement that ends in p says
 * what it changed.
 */
static char *
apply_substitutions(
	const char *name,
	int links_only,
	int report)
{
	int matched;
	char *next;
	struct substitution *rule;
	char *current;

	current = strdup(name);

	/* Handles the current availability. */
	if (current == NULL)
		return NULL;

	/* Tries each replacement in turn. */
	for (rule = substitutions; rule != NULL; rule = rule->next) {
		/* A name of a symbolic link's contents meets only the replacements that reach them. */
		if (links_only && !rule->link_contents)
			continue;
		next = replace_once(current, rule, &matched);

		/* Handles the next availability. */
		if (next == NULL) {
			free(current);
			return NULL;
		}

		/* The first replacement that matches decides the name. */
		if (matched) {
			if (report && rule->print)
				fprintf(stderr, "%s >> %s\n", current, next);
			free(current);
			current = next;
			break;
		}
		free(next);
	}

	/* Returns the computed result. */
	return current;
}

/*
 * Applies one replacement to a name and returns the new name, or NULL when
 * there is no memory.  matched says whether there was a match.
 *
 * As in ed, ^ matches only at the start of the name, and with g an empty
 * match right after the previous match is not one.
 */
static char *
replace_once(
	const char *input,
	const struct substitution *rule,
	int *matched)
{
	struct name_builder name;
	regmatch_t matches[10];
	const char *replacement;
	size_t input_length;
	size_t group_length;
	size_t start;
	size_t match_start;
	size_t match_end;
	size_t previous_end;
	size_t next;
	int have_previous;
	int group;
	int flags;
	int error;

	/* Room for the new name, which grows when the replacement needs it. */
	input_length = strlen(input);
	name.length = 0;
	name.capacity = input_length + strlen(rule->replacement) + 32U;
	name.text = malloc(name.capacity);
	if (name.text == NULL)
		return NULL;

	/* Goes through the matches from the start of the name. */
	*matched = 0;
	start = 0;
	previous_end = 0;
	have_previous = 0;
	for (;;) {
		/* The whole name is given, so that the regex sees the character before start. */
		flags = REG_STARTEND;
		if (start > 0)
			flags |= REG_NOTBOL;
		matches[0].rm_so = (regoff_t)start;
		matches[0].rm_eo = (regoff_t)input_length;
		error = regexec(&rule->expression, input, 10, matches, flags);
		if (error != 0)
			break;
		match_start = (size_t)matches[0].rm_so;
		match_end = (size_t)matches[0].rm_eo;

		/* An empty match right after the previous one is skipped, and the character after it stays. */
		if (match_start == match_end && have_previous && match_start == previous_end) {
			if (match_start >= input_length)
				break;
			next = multibyte_next(input, input_length, match_start, NULL);
			error = name_append(&name, input + match_start, next - match_start);
			if (error != 0)
				goto fail;
			start = next;
			continue;
		}

		/* The text before the match stays. */
		*matched = 1;
		have_previous = 1;
		previous_end = match_end;
		error = name_append(&name, input + start, match_start - start);
		if (error != 0)
			goto fail;

		/* Writes the replacement, with & and \1 to \9 standing for what matched. */
		for (replacement = rule->replacement; *replacement != '\0'; replacement++) {
			group = -1;

			/* Which group the character stands for, if any; a backslash quotes others. */
			if (*replacement == '&') {
				group = 0;
			} else if (*replacement == '\\' && replacement[1] >= '0' && replacement[1] <= '9') {
				replacement++;
				group = *replacement - '0';
			} else if (*replacement == '\\' && replacement[1] != '\0') {
				replacement++;
			}

			/* A character of the replacement itself. */
			if (group < 0) {
				error = name_append(&name, replacement, 1);
				if (error != 0)
					goto fail;
				continue;
			}

			/* A group that took no part in the match adds nothing. */
			if (matches[group].rm_so < 0)
				continue;
			group_length = (size_t)(matches[group].rm_eo - matches[group].rm_so);
			error = name_append(&name, input + matches[group].rm_so, group_length);
			if (error != 0)
				goto fail;
		}
		start = match_end;

		/* Without g the first match is the only one. */
		if (!rule->global)
			break;

		/* Past an empty match, the next one starts after the character it stood before. */
		if (match_start == match_end) {
			if (match_end >= input_length)
				break;
			next = multibyte_next(input, input_length, match_end, NULL);
			error = name_append(&name, input + match_end, next - match_end);
			if (error != 0)
				goto fail;
			start = next;
		}
	}

	/* The rest of the name, and its end. */
	error = name_append(&name, input + start, input_length - start);
	if (error != 0)
		goto fail;
	name.text[name.length] = '\0';

	/* Succeeded: the new name, which the caller frees. */
	return name.text;

fail:
	free(name.text);
	return NULL;
}

/*
 * Appends bytes to a name being built, keeping room for its NUL.  Returns 0,
 * or -1 when there is no memory.
 */
static int
name_append(
	struct name_builder *name,
	const char *bytes,
	size_t count)
{
	char *text;
	size_t needed;
	size_t capacity;

	/* A name too long to measure cannot be made. */
	if (count > SIZE_MAX - name->length - 1U)
		return -1;

	/* Grows the name when the bytes and the NUL do not fit. */
	needed = name->length + count + 1U;
	if (needed > name->capacity) {
		capacity = needed;
		if (needed <= SIZE_MAX / 2U)
			capacity = needed * 2U;
		text = realloc(name->text, capacity);
		if (text == NULL)
			return -1;
		name->text = text;
		name->capacity = capacity;
	}

	/* Succeeded: the bytes are at the end. */
	memcpy(name->text + name->length, bytes, count);
	name->length += count;
	return 0;
}

/*
 * Tells whether a pattern selects a name: by matching the whole name, or the
 * name of a directory above it unless -d keeps a directory to its own entry.
 * Returns the length of the part it matches, or 0.  The name is cut short to
 * compare each part, and is whole again on return.
 */
static size_t
pattern_selects(
	const char *pattern,
	char *name)
{
	size_t length;
	char ended;
	int different;

	/* A name that differs before the first special character is not selected; most end here. */
	length = strcspn(pattern, PATTERN_SPECIALS);
	different = strncmp(pattern, name, length);
	if (different != 0)
		return 0;

	/* Compares the whole name, then each directory above it, without the slashes after them. */
	length = without_slashes(name, strlen(name));
	for (;;) {
		ended = name[length];
		name[length] = '\0';
		different = fnmatch(pattern, name, 0);
		if (different != 0 && pattern_is_name)
			different = strcmp(pattern, name);
		name[length] = ended;
		if (different == 0)
			return length;

		/* Goes on to the directory the part is in, when there is one to compare. */
		length = part_above(name, length);
		if (length == 0)
			return 0;
	}
}

/* Cuts a length of a name to end before the slashes after it, but not to nothing. */
static size_t
without_slashes(
	const char *name,
	size_t length)
{
	/* A name that is one slash stays one. */
	while (length > 1U && name[length - 1U] == '/')
		length--;

	/* The length of the part that is compared. */
	return length;
}

/*
 * Tells the length of the directory that a part of a name is in, which is
 * what is compared after that part, or 0 when there is none to compare.
 */
static size_t
part_above(
	const char *name,
	size_t length)
{
	/* With -d what lies under a directory is not selected by its name. */
	if (write_no_descent)
		return 0;

	/* Goes back to the slash after the directory the part is in; the root is no such directory. */
	while (length > 0 && name[length - 1U] != '/')
		length--;
	if (length <= 1U)
		return 0;

	/* The directory's own name, without the slashes after it. */
	length = without_slashes(name, length);
	return length;
}

/*
 * Makes the tables that the names of a run of members are looked up in: the
 * patterns without special characters sorted, the others by their index.
 * Returns 0, or -1 when there is not the memory.
 */
static int
index_patterns(
	char **patterns,
	int pattern_count)
{
	const char *special;
	int index;

	/* With no pattern there is nothing to look up. */
	literal_patterns = NULL;
	literal_count = 0;
	special_patterns = NULL;
	special_count = 0;
	if (pattern_count == 0)
		return 0;

	/* Each table is as large as the patterns could make it. */
	literal_patterns = calloc((size_t)pattern_count, sizeof(*literal_patterns));
	if (literal_patterns == NULL)
		return -1;

	/* The second table, for the patterns that fnmatch compares. */
	special_patterns = calloc((size_t)pattern_count, sizeof(*special_patterns));
	if (special_patterns == NULL) {
		free(literal_patterns);
		literal_patterns = NULL;
		return -1;
	}

	/* Puts each pattern in the table that its characters call for. */
	for (index = 0; index < pattern_count; index++) {
		/* An empty pattern matches no name; it is left out, and reported as not found. */
		if (patterns[index][0] == '\0')
			continue;

		/* A pattern with a special character is matched member by member. */
		special = strpbrk(patterns[index], PATTERN_SPECIALS);
		if (special != NULL) {
			special_patterns[special_count] = index;
			special_count++;
			continue;
		}

		/* A plain name is looked up. */
		literal_patterns[literal_count].name = patterns[index];
		literal_patterns[literal_count].index = index;
		literal_count++;
	}

	/* Sorts the plain names, so that the equal ones lie together. */
	qsort(literal_patterns, (size_t)literal_count, sizeof(*literal_patterns), compare_literals);

	/* Succeeded: the tables hold every pattern that can match. */
	return 0;
}

/* Orders two plain patterns by their bytes, then by the order they were given. */
static int
compare_literals(
	const void *first,
	const void *second)
{
	const struct literal_pattern *left;
	const struct literal_pattern *right;
	int order;

	/* The two entries compared. */
	left = first;
	right = second;

	/* By the bytes, not by the collating order of the locale: only equal names are of interest. */
	order = strcmp(left->name, right->name);
	if (order != 0)
		return order;

	/* Equal names keep the order they were given in. */
	return left->index - right->index;
}

/* Tells where the first plain pattern equal to a name lies in the table, or -1. */
static int
find_literal(
	const char *name)
{
	int low;
	int high;
	int middle;
	int order;

	/* Halves the table until the first entry that is not before the name. */
	low = 0;
	high = literal_count;
	while (low < high) {
		middle = low + (high - low) / 2;
		order = strcmp(literal_patterns[middle].name, name);
		if (order < 0)
			low = middle + 1;
		else
			high = middle;
	}

	/* A name after every entry is in no entry. */
	if (low == literal_count)
		return -1;

	/* The entry found may be the next name in order. */
	order = strcmp(literal_patterns[low].name, name);
	if (order != 0)
		return -1;

	/* Succeeded: the first of the entries with the name. */
	return low;
}

/*
 * Tells whether the patterns select a member of a name, as -c and -n bend
 * them.  With none every member is selected.  With -c a member is selected
 * when no pattern selects it.  With -n a pattern selects the first member
 * that matches it and no other, though what lies under a directory it
 * selected still is.  found is what note_matches reported for the name.
 * Returns 1 when the member is selected, else 0.
 */
static int
select_member(
	char *name,
	char **patterns,
	int pattern_count,
	int found)
{
	size_t length;
	int index;
	int different;

	/* With no pattern every member is selected. */
	if (pattern_count == 0)
		return 1;

	/*
	 * Without -n the order of the patterns does not matter, and what
	 * note_matches found is the answer.  With -c it is the other way round:
	 * what no pattern selects is what is wanted.
	 */
	if (!select_first_only) {
		if (!select_inverted)
			return found;
		if (found)
			return 0;
		return 1;
	}

	/* With -n the patterns are tried in the order they were given. */
	for (index = 0; index < pattern_count; index++) {
		/* With -n a pattern that has selected its member, whose name it is now, selects only what lies under it. */
		if ((pattern_marks[index] & PATTERN_USED) != 0) {
			length = strlen(patterns[index]);
			different = strncmp(name, patterns[index], length);
			if (different == 0 && name[length] == '/' && name[length + 1U] != '\0' && !write_no_descent)
				return 1;
			continue;
		}

		/* Compares the name with a pattern that is still one. */
		length = pattern_selects(patterns[index], name);
		if (length == 0)
			continue;

		/*
		 * The name of the member takes the place of the pattern, for the rest
		 * of the run.  The tables note_matches reads keep the operand's own
		 * text: it was marked for this member before, and stays so.
		 */
		patterns[index] = strndup(name, length);
		if (patterns[index] == NULL) {
			fprintf(stderr, "%s: out of memory\n", program_name);
			exit(1);
		}
		pattern_marks[index] |= PATTERN_USED;

		/* Succeeded: the pattern selects the member. */
		return 1;
	}

	/* No pattern selects the member. */
	return 0;
}

/*
 * Marks every pattern that a member of a name matches.  Returns 1 when some
 * pattern selects the member, else 0.
 */
static int
note_matches(
	char *name,
	char **patterns)
{
	size_t length;
	int position;
	int index;
	int found;

	/* The plain names are looked up. */
	found = mark_literals(name);

	/* A pattern with a special character is skipped once it is marked and the member is known to be selected. */
	for (position = 0; position < special_count; position++) {
		index = special_patterns[position];
		if (found && (pattern_marks[index] & PATTERN_MATCHED) != 0)
			continue;
		length = pattern_selects(patterns[index], name);
		if (length == 0)
			continue;
		pattern_marks[index] |= PATTERN_MATCHED;
		found = 1;
	}

	/* Whether a pattern selects the member. */
	return found;
}

/*
 * Marks the plain patterns that a member of a name matches, comparing the
 * parts of the name that pattern_selects compares.  Returns 1 when one of them
 * selects the member, else 0.  The name is cut short to compare each part, and
 * is whole again on return.
 */
static int
mark_literals(
	char *name)
{
	size_t length;
	int entry;
	int found;
	int different;
	char ended;

	/* With no plain name there is nothing to look up. */
	if (literal_count == 0)
		return 0;

	/* Looks up the whole name, then each directory above it. */
	found = 0;
	length = without_slashes(name, strlen(name));
	for (;;) {
		/* Cuts the name to the part and looks it up. */
		ended = name[length];
		name[length] = '\0';
		entry = find_literal(name);

		/* Marks the patterns that are the part, when there are any. */
		if (entry >= 0) {
			found = 1;

			/* The patterns of one name lie together and are marked at once, so a marked first one means all are. */
			if ((pattern_marks[literal_patterns[entry].index] & PATTERN_MATCHED) == 0) {
				for (; entry < literal_count; entry++) {
					different = strcmp(literal_patterns[entry].name, name);
					if (different != 0)
						break;
					pattern_marks[literal_patterns[entry].index] |= PATTERN_MATCHED;
				}
			}
		}
		name[length] = ended;

		/* Goes on to the directory the part is in, when there is one to compare. */
		length = part_above(name, length);
		if (length == 0)
			break;
	}

	/* Whether a plain name selects the member. */
	return found;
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
	int error;

	/* The padding belongs to the payload. */
	error = skip_to(archive_bytes_read + length + payload_padding(length));
	if (error != 0)
		return -1;

	/* Succeeded: the archive stands at the next header. */
	return 0;
}

/*
 * Reads the archive on to a position, counted as archive_bytes_read is.
 * Returns 0, or -1 when it could not be read so far.
 */
static int
skip_to(
	uint64_t position)
{
	size_t amount;
	unsigned char buffer[4096];
	uint64_t total;
	int broken;

	/* A read error ends the archive. */
	broken = ferror(archive_file);
	if (broken)
		return -1;

	/* Continue while the operation condition remains true. */
	while (archive_bytes_read < position) {
		total = position - archive_bytes_read;
		amount = total < sizeof(buffer) ? (size_t)total : sizeof(buffer);

		/* Handles a failed read all operation. */
		if (read_all(archive_file, buffer, amount) != 1)
			return -1;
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
	static char extract_buffer[EXTRACT_BUFFER_SIZE];
	char *template;
	size_t length;
	int descriptor;
	FILE *output;
	int replaces;
	int failed;
	int error;

	length = strlen(path) + 16;
	failed = 0;

	/* Handles a failed make parents operation. */
	if (make_parents(path) != 0)
		return -1;

	/*
	 * A path that holds nothing takes the file under its own name, which
	 * saves the rename.  What is there stays until its replacement is whole.
	 */
	descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, S_IRUSR | S_IWUSR);
	if (descriptor < 0 && errno != EEXIST)
		return -1;
	replaces = 0;
	if (descriptor < 0)
		replaces = 1;
	template = malloc(length);

	/* Handles the template availability. */
	if (template == NULL) {
		if (descriptor >= 0) {
			close(descriptor);
			unlink(path);
		}

		/* Reports operation failure. */
		return -1;
	}

	/* The name the data is written under: the path, or a temporary one beside it. */
	(void)snprintf(template, length, "%s%s", path, replaces ? ".pax.XXXXXX" : "");
	if (replaces)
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

	/*
	 * Gathers the data in a large buffer, which every extracted file
	 * reuses: the stream is closed before this function returns.  The
	 * stream has not been used yet, so the call cannot fail.
	 */
	(void)setvbuf(output, extract_buffer, _IOFBF, sizeof(extract_buffer));

	/* Handles a failed copy stream operation. */
	if (copy_stream(archive_file, output, size) != 0)
		failed = 1;

	/* Closes the stream in any case, since the next file uses its buffer. */
	error = fclose(output);
	if (error != 0)
		failed = 1;

	/* Handles an operation failure. */
	if (!failed && replaces && remove_existing(path, 0) != 0)
		failed = 1;

	/* Handles an operation failure. */
	if (!failed && replaces && rename(template, path) != 0)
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

/* Makes the directories above a path that are not there; see check_parents. */
static int
make_parents(
	const char *path)
{
	int error;

	/* Goes over them, making the missing ones. */
	error = check_parents(path, 1);
	if (error != 0)
		return -1;

	/* Succeeded: the path has a directory to be in. */
	return 0;
}

/*
 * Checks that everything above a path is a directory, and not a link to one,
 * which would lead elsewhere.  A missing one is made when create is set.
 * Returns 0, or -1 with errno set.
 */
static int
check_parents(
	const char *path,
	int create)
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
			if (!S_ISDIR(status.st_mode)) {
				free(copy);

				/* A link would lead elsewhere; any other file holds no names. */
				errno = ENOTDIR;
				if (S_ISLNK(status.st_mode))
					errno = ELOOP;

				/* Reports operation failure. */
				return -1;
			}
		} else if (errno == ENOENT && create) {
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

	count = (size_t)payload_padding(size);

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
	uint64_t member_end;
	int failed;
	int error;

	/* Copies the body; one that cannot be written is reported, once, so the mark of it goes. */
	member_end = archive_bytes_read + size + payload_padding(size);
	error = copy_stream(archive_file, stdout, size);
	failed = ferror(stdout);
	if (error != 0 && failed) {
		warn_path("write", name);
		clearerr(stdout);
	}

	/* Passes over the padding, and what is left of a body that was not written. */
	error = skip_to(member_end);
	if (error != 0)
		return -1;

	/* Succeeded: the archive stands at the next member. */
	return 0;
}
