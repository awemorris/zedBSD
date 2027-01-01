/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The package commands' shared declarations.
 *
 * sysinst installs a package (a gzip-compressed ustar archive whose first
 * members are +META and +MANIFEST), removes it again, and answers questions
 * about what is installed.  Each installed package has a record under
 * ROOT/var/pkg/db/NAME/ (db.c): its +META, its +MANIFEST, +DIRS (the
 * directories the install made), +SOURCE (where it came from) and +DEPENDS
 * (the names of the packages it needs, one a line).  The ports framework
 * writes the same records.
 *
 * The packages themselves come from a file or from a repository: a
 * directory (an HTTP(S) or file URL) that holds, for each machine, an INDEX
 * (one line a package) and the package files the INDEX names with their
 * sizes and SHA-256 (repo.c).
 *
 * Every function that touches the file system reports what went wrong on
 * the standard error stream, naming the path, and returns an errno value
 * (0 for success); the callers only pass the value on.
 */

#ifndef USERLAND_BASE_SYSINST_PKG_H
#define USERLAND_BASE_SYSINST_PKG_H

#include <stddef.h>
#include <stdint.h>

/* The longest path, name, version and field the tool holds. */
#define PKG_PATH_MAX		512U
#define PKG_NAME_MAX		64U
#define PKG_VERSION_MAX		64U
#define PKG_FIELD_MAX		256U
#define PKG_DEPENDS_MAX		1024U

/* The largest record file (+META, +MANIFEST, +DIRS) the tool reads. */
#define PKG_RECORD_FILE_MAX	(64U * 1024U * 1024U)

/* The largest package file, and the largest archive it may inflate to. */
#define PKG_PACKAGE_FILE_MAX	0xc0000000U
#define PKG_ARCHIVE_MAX		0xc0000000U

/* The largest INDEX file, and the most packages and the longest line it may have. */
#define PKG_INDEX_FILE_MAX	(8U * 1024U * 1024U)
#define PKG_INDEX_ENTRIES_MAX	16384U
#define PKG_INDEX_LINE_MAX	4096U

/* The most files one package may name in its manifest. */
#define PKG_ENTRIES_MAX		(1U << 20)

/* The most depth of directories the removal of a tree walks down. */
#define PKG_TREE_DEPTH_MAX	32U

/*
 * What every command works with: where the system root is, which
 * repository and machine the package files are for, and whether the user
 * asked to override a refusal.
 */
struct pkg_conf {
	/* The directory the system is under; empty for the running system. */
	char root[PKG_PATH_MAX];

	/* Whether the root was asked for (-r or PKG_ROOT), which lets a user other than root write. */
	int root_given;

	/*
	 * The repository's URL (https://..., http://... or file:///...),
	 * from the built-in default, /etc/pkg.conf or PKG_REPO.  The index
	 * of this machine's packages is at REPO/ARCH/INDEX.
	 */
	char repo[PKG_PATH_MAX];

	/*
	 * The program that downloads (FETCH in /etc/pkg.conf), run as
	 * "PROGRAM -q -o FILE URL".  Empty means /bin/fetch, or
	 * /usr/bin/fetch where that is where it is.
	 */
	char fetch[PKG_PATH_MAX];

	/* The machine and ABI a package must be made for. */
	char arch[PKG_FIELD_MAX];
	char abi[PKG_FIELD_MAX];

	/* Whether -f was given. */
	int force;
};

/*
 * A package's +META: the description of one package.  Each field is the
 * value of the key of the same name; flatsize is the bytes of the regular
 * files the package installs.
 */
struct pkg_meta {
	char name[PKG_NAME_MAX];
	char version[PKG_VERSION_MAX];
	char origin[PKG_FIELD_MAX];
	char arch[PKG_FIELD_MAX];
	char abi[PKG_FIELD_MAX];
	char prefix[PKG_PATH_MAX];
	char comment[PKG_FIELD_MAX];
	char www[PKG_FIELD_MAX];
	char license[PKG_FIELD_MAX];
	char depends[PKG_DEPENDS_MAX];
	uint64_t flatsize;

	/* The base ABI version the package was built for; 0 when +META has no base-abi. */
	unsigned base_abi;
};

/* The two kinds of line a +MANIFEST has. */
enum pkg_entry_kind {
	PKG_ENTRY_FILE,
	PKG_ENTRY_LINK
};

/*
 * One line of a +MANIFEST: a regular file with its permission bits and
 * SHA-256, or a symbolic link with its target.  The strings belong to the
 * manifest that holds the entry.
 */
struct pkg_entry {
	enum pkg_entry_kind kind;
	const char *path;
	const char *target;
	unsigned mode;
	uint8_t digest[32];
};

/*
 * A +MANIFEST read into memory, its entries sorted by path so that a path
 * is found by bisection.  The text is the manifest's own copy that the
 * entries' strings point into.
 */
struct pkg_manifest {
	struct pkg_entry *entry;
	size_t count;
	size_t capacity;
	char *text;
};

/* A list of names (packages or directories), each string owned by the list. */
struct pkg_names {
	char **item;
	size_t count;
	size_t capacity;
};

/*
 * One line of a repository's INDEX: a package the repository has.  The
 * file is the package's file name in the machine's directory, size and
 * digest are what the downloaded file must be, abi is the ABI the
 * package is made for, and base_abi is the base ABI version it needs (0 when
 * the INDEX line states none).
 */
struct pkg_index_entry {
	char name[PKG_NAME_MAX];
	char version[PKG_VERSION_MAX];
	char origin[PKG_FIELD_MAX];
	char comment[PKG_FIELD_MAX];
	char depends[PKG_DEPENDS_MAX];
	char file[PKG_FIELD_MAX];
	char abi[PKG_FIELD_MAX];
	uint64_t size;
	unsigned base_abi;
	uint8_t digest[32];
};

/* A repository's INDEX read into memory, one entry for each package name. */
struct pkg_index {
	struct pkg_index_entry *entry;
	size_t count;
	size_t capacity;
};

/*
 * How an install is made: where the package came from, and whether it
 * replaces the installed version of the same package.  A request that
 * names the package it expects refuses a file that is another one.
 */
struct install_request {
	/* The text of +SOURCE, or NULL for the package's own origin or file. */
	const char *source;

	/* The name and version the file must be (the INDEX's), or NULL for no check. */
	const char *expect_name;
	const char *expect_version;

	/* Whether the package is the new version of an installed one. */
	int replace;
};

/*
 * What a record holds, as text: the package's +META and +MANIFEST are
 * kept as the package gave them, the others are made by the install.
 */
struct pkg_record {
	const char *meta;
	size_t meta_length;
	const char *manifest;
	size_t manifest_length;
	const char *dirs;
	size_t dirs_length;
	const char *source;
	size_t source_length;
	const char *depends;
	size_t depends_length;
};

/* util.c */
void pkg_error(const char *format, ...);
void pkg_warning(const char *format, ...);
int pkg_read_file(const char *path, size_t limit, char **text, size_t *length);
int pkg_write_file(const char *path, const char *text, size_t length, unsigned mode);
int pkg_sha256_file(const char *path, uint8_t digest[32]);
void pkg_digest_text(const uint8_t digest[32], char text[65]);
int pkg_parse_positive(const char *text, size_t length, unsigned *value);
int pkg_join(char *output, size_t capacity, const char *first, const char *second);
int pkg_path_plain(const char *path);
int pkg_path_under(const char *path, const char *prefix);
int pkg_name_valid(const char *name);
int pkg_mkdir_p(const char *root, const char *path, struct pkg_names *created);
int pkg_mkdir_all(const char *path);
int pkg_remove_tree(const char *path);
int pkg_names_add(struct pkg_names *names, const char *name);
void pkg_names_sort(struct pkg_names *names);
void pkg_names_free(struct pkg_names *names);
int pkg_names_has(const struct pkg_names *names, const char *name);

/* conf.c */
int conf_init(struct pkg_conf *conf, const char *root, const char *settings);
int conf_require_writer(const struct pkg_conf *conf);
unsigned conf_base_abi(const struct pkg_conf *conf);
void conf_base_abi_note(const struct pkg_conf *conf);

/* meta.c */
int meta_parse(const char *text, size_t length, struct pkg_meta *meta);
int meta_format(const struct pkg_meta *meta, char *output, size_t capacity, size_t *length);
int meta_next_depend(const char **cursor, char *name, size_t capacity);
int meta_index_parse(const char *text, size_t length, struct pkg_index *index);
void meta_index_free(struct pkg_index *index);
const struct pkg_index_entry *meta_index_find(const struct pkg_index *index, const char *name);
int version_compare(const char *first, const char *second);

/* manifest.c */
int manifest_parse(const char *text, size_t length, const char *prefix, struct pkg_manifest *manifest);
void manifest_free(struct pkg_manifest *manifest);
const struct pkg_entry *manifest_find(const struct pkg_manifest *manifest, const char *path);
int manifest_mode_parse(const char *text, unsigned *mode);
unsigned manifest_verify(const struct pkg_conf *conf, const char *name, const struct pkg_manifest *manifest);

/* db.c */
int db_record_path(const struct pkg_conf *conf, const char *name, const char *file, char *output, size_t capacity);
int db_exists(const struct pkg_conf *conf, const char *name);
int db_list(const struct pkg_conf *conf, struct pkg_names *names);
int db_read_file(const struct pkg_conf *conf, const char *name, const char *file, char **text, size_t *length);
int db_load_meta(const struct pkg_conf *conf, const char *name, struct pkg_meta *meta);
int db_load_manifest(const struct pkg_conf *conf, const char *name, struct pkg_manifest *manifest);
int db_load_dirs(const struct pkg_conf *conf, const char *name, struct pkg_names *dirs);
int db_write(const struct pkg_conf *conf, const char *name, const struct pkg_record *record);
int db_replace(const struct pkg_conf *conf, const char *name, const struct pkg_record *record);
int db_remove(const struct pkg_conf *conf, const char *name);
int db_dependents(const struct pkg_conf *conf, const char *name, struct pkg_names *dependents);

/* archive.c */
int archive_load(const char *path, uint8_t **archive, size_t *length);

/* install.c */
int install_package(const struct pkg_conf *conf, const char *file);
int upgrade_package_file(const struct pkg_conf *conf, const char *file);
int install_package_as(const struct pkg_conf *conf, const char *file, const struct install_request *request);

/* remove.c */
int uninstall_package(const struct pkg_conf *conf, const char *name);
unsigned remove_entry(const struct pkg_conf *conf, const char *name, const struct pkg_entry *entry);

/* repo.c */
int repo_load_index(const struct pkg_conf *conf, struct pkg_index *index);
int repo_cached_index(const struct pkg_conf *conf, struct pkg_index *index);
int repo_fetch_package(const struct pkg_conf *conf, const struct pkg_index_entry *entry, char *path, size_t capacity);
void repo_cache_forget(const struct pkg_conf *conf, const char *file);
void repo_cache_forget_version(const struct pkg_conf *conf, const char *name, const char *version);

/* update.c */
int repo_install(const struct pkg_conf *conf, char **names, int count);
int update_package(const struct pkg_conf *conf, const char *name);
int upgrade_all(const struct pkg_conf *conf, int dry_run, unsigned *changed);

/* query.c */
int query_info(const struct pkg_conf *conf, const char *name, int files);
int query_search(const struct pkg_conf *conf, const char *term);
int query_which(const struct pkg_conf *conf, const char *path);
int query_verify(const struct pkg_conf *conf, const char *name);

#endif
