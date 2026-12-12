/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sysinst: system upgrade and package management CLI for zedBSD.
 */

#include "sysinst.h"
#include "../../desktop/installer/admin/index.h"
#include "../../desktop/installer/admin/payload.h"
#include "../../desktop/installer/admin/release.h"
#include "../../desktop/installer/admin/unpack.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

int
su_become_root(void)
{
	if (geteuid() != 0) {
		fprintf(stderr, "sysinst: must run as root\n");
		return EPERM;
	}
	if (setresgid(0, 0, 0) != 0 || setresuid(0, 0, 0) != 0)
		return errno;
	umask(022);
	signal(SIGPIPE, SIG_IGN);
	return 0;
}

/*
 * Takes the lock that keeps two sysinst commands from changing the system at
 * once.  Returns the descriptor that holds it (it is kept to the end of the
 * command), -1 when another sysinst holds it, or -2 when it cannot be taken.
 */
int
su_take_lock(void)
{
	int root_fd;
	int fd;
	int error;

	/* Opens the base system's root and the place of the lock. */
	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0)
		return -2;
	(void)mkdirat(root_fd, "run", 0755);
	fd = openat(root_fd, SYSINST_LOCK_REL, O_WRONLY | O_CREAT | O_NOFOLLOW, 0600);
	close(root_fd);
	if (fd < 0)
		return -2;

	/* Takes it, or finds that another command has it. */
	error = flock(fd, LOCK_EX | LOCK_NB);
	if (error != 0) {
		error = errno;
		close(fd);
		if (error == EWOULDBLOCK)
			return -1;
		return -2;
	}

	/* Succeeded: the lock is held while fd is open. */
	return fd;
}

/*
 * Asks for the newest release offered, the pre-releases among them when
 * prereleases is not 0 (whatever /etc/installer-helper.conf says).  The
 * reason of a failure goes to stderr.  Returns 0 with the release in out,
 * ENOENT when none is offered, or the error.
 */
static int
su_query_latest_release(int prereleases, struct release_asset *out)
{
	struct release_asset *list;
	unsigned count;
	int err;

	memset(out, 0, sizeof(*out));
	list = calloc(RELEASE_LIST_MAX, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	err = payload_release_list(stderr, -1, prereleases, list, RELEASE_LIST_MAX, &count);
	if (err == 0 && count == 0U)
		err = ENOENT;
	if (err == 0)
		*out = list[0];
	free(list);
	return err;
}

struct su_stage_ctx {
	int root_fd;
	struct su_op *ops;
	size_t count;
	size_t cap;
	int dry_run;
};

static int
su_push_op(struct su_stage_ctx *ctx, enum su_op_kind kind, const char *src, const char *dst, uint32_t mode)
{
	if (ctx->count >= ctx->cap) {
		size_t new_cap = (ctx->cap == 0U) ? 256U : ctx->cap * 2U;
		struct su_op *next = realloc(ctx->ops, new_cap * sizeof(*next));
		if (next == NULL)
			return ENOMEM;
		ctx->ops = next;
		ctx->cap = new_cap;
	}
	struct su_op *op = &ctx->ops[ctx->count++];
	memset(op, 0, sizeof(*op));
	op->kind = kind;
	op->mode = mode;
	if (src != NULL)
		snprintf(op->src, sizeof(op->src), "%s", src);
	if (dst != NULL)
		snprintf(op->dst, sizeof(op->dst), "%s", dst);
	return 0;
}

static int
su_on_unpacked_entry(void *context, const char *path, enum unpack_kind kind, uint64_t bytes)
{
	struct su_stage_ctx *ctx = context;
	enum su_path_class cls;
	char src_rel[512];

	(void)bytes;
	while (*path == '/')
		path++;
	if (path[0] == '\0')
		return 0;

	cls = su_classify_path(path);
	if (cls == SU_CLASS_PRESERVE)
		return 0;

	if (kind == UNPACK_DIRECTORY)
		return su_push_op(ctx, SU_OP_MKDIR, NULL, path, 0755U);

	snprintf(src_rel, sizeof(src_rel), "var/db/sysinst/work/stage/tree/%s", path);
	if (cls == SU_CLASS_CONFIG_ETC) {
		struct stat st;
		if (fstatat(ctx->root_fd, path, &st, AT_SYMLINK_NOFOLLOW) == 0) {
			/* Existing /etc config: preserve user edits by writing .etc-new. */
			return su_push_op(ctx, SU_OP_RENAME_ETC_NEW, src_rel, path, 0U);
		}
	}
	return su_push_op(ctx, SU_OP_RENAME, src_rel, path, 0U);
}

static int
su_clear_dir_fd(int dir_fd)
{
	int dup_fd;
	DIR *dir;
	struct dirent *ent;
	int err = 0;

	dup_fd = dup(dir_fd);
	if (dup_fd < 0)
		return errno;
	dir = fdopendir(dup_fd);
	if (dir == NULL) {
		err = errno;
		close(dup_fd);
		return err;
	}
	while ((ent = readdir(dir)) != NULL) {
		struct stat st;

		if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
			continue;
		if (fstatat(dir_fd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
			if (errno == ENOENT)
				continue;
			err = errno;
			break;
		}
		if (S_ISDIR(st.st_mode)) {
			int sub_fd = openat(dir_fd, ent->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
			if (sub_fd < 0) {
				err = errno;
				break;
			}
			err = su_clear_dir_fd(sub_fd);
			close(sub_fd);
			if (err != 0)
				break;
			if (unlinkat(dir_fd, ent->d_name, AT_REMOVEDIR) != 0) {
				err = errno;
				break;
			}
		} else {
			if (unlinkat(dir_fd, ent->d_name, 0) != 0) {
				err = errno;
				break;
			}
		}
	}
	closedir(dir);
	return err;
}

static void
su_clear_stage_tree(int root_fd)
{
	int fd = openat(root_fd, "var/db/sysinst/work/stage/tree", O_RDONLY | O_DIRECTORY);
	if (fd >= 0) {
		(void)su_clear_dir_fd(fd);
		close(fd);
	}
}

static int
su_ensure_dirs(int root_fd)
{
	static const char *const dirs[] = {
		"run",
		"var",
		"var/db",
		"var/db/sysinst",
		"var/db/sysinst/work",
		"var/db/sysinst/work/stage",
		"var/db/sysinst/work/stage/tree",
		"var/db/installer"
	};
	size_t i;

	for (i = 0U; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		if (mkdirat(root_fd, dirs[i], 0755) != 0 && errno != EEXIST)
			return errno;
	}
	if (mkdirat(root_fd, "run/installer-helper", 0700) != 0 && errno != EEXIST)
		return errno;
	return 0;
}

static int
su_write_all(int fd, const uint8_t *buf, size_t len)
{
	size_t off = 0U;

	while (off < len) {
		ssize_t w = write(fd, buf + off, len - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (w == 0)
			return EIO;
		off += (size_t)w;
	}
	return 0;
}

static int
su_apply_boot_kernel(int root_fd, struct payload *payload, const struct installer_index *index)
{
	const struct payload_member *km;
	uint8_t buf[8192];
	uint64_t remaining;
	unsigned b;
	int kfd;
	int out_fd;
	int err = 0;

	if (payload_find(payload, "boot/vmunix", &km) != 0)
		return 0;

	for (b = 0U; b < index->boot_count; b++) {
		if (strcmp(index->boot[b].name, "boot/vmunix") == 0 ||
		    strcmp(index->boot[b].place, "/boot/vmunix") == 0) {
			if (km->bytes != index->boot[b].bytes) {
				err = EFBIG;
				fprintf(stderr, "sysinst: kernel size mismatch\n");
				syslog(LOG_ERR, "sysinst: kernel size mismatch");
				return err;
			}
			break;
		}
	}

	err = payload_open(payload, "boot/vmunix", km->bytes, &kfd);
	if (err != 0) {
		fprintf(stderr, "sysinst: kernel open failed: %s\n", strerror(err));
		syslog(LOG_ERR, "sysinst: kernel open failed: %s", strerror(err));
		return err;
	}

	out_fd = openat(root_fd, "var/db/sysinst/work/stage/vmunix",
	    O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
	if (out_fd < 0) {
		err = errno;
		close(kfd);
		fprintf(stderr, "sysinst: kernel stage open failed: %s\n", strerror(err));
		syslog(LOG_ERR, "sysinst: kernel stage open failed: %s", strerror(err));
		return err;
	}

	remaining = km->bytes;
	while (remaining > 0U) {
		size_t chunk = (remaining < sizeof(buf)) ? (size_t)remaining : sizeof(buf);
		ssize_t r = read(kfd, buf, chunk);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			err = errno;
			break;
		}
		if (r == 0) {
			err = EIO;
			break;
		}
		err = su_write_all(out_fd, buf, (size_t)r);
		if (err != 0)
			break;
		remaining -= (uint64_t)r;
	}
	close(kfd);

	if (err == 0 && fsync(out_fd) != 0)
		err = errno;
	close(out_fd);

	if (err != 0) {
		(void)unlinkat(root_fd, "var/db/sysinst/work/stage/vmunix", 0);
		fprintf(stderr, "sysinst: kernel extract failed: %s\n", strerror(err));
		syslog(LOG_ERR, "sysinst: kernel extract failed: %s", strerror(err));
		return err;
	}

	err = su_kernel_apply(root_fd, "var/db/sysinst/work/stage/vmunix");
	if (err != 0) {
		fprintf(stderr, "sysinst: kernel apply failed: %s\n", strerror(err));
		syslog(LOG_ERR, "sysinst: kernel apply failed: %s", strerror(err));
		return err;
	}
	return 0;
}

/*
 * Fills the version record of an upgrade to a release: the release's tag,
 * date and pre-release mark (the release's own, not the run's -p), and the
 * SHA-256 of the kernel now at /boot/vmunix (empty when it cannot be read).
 */
static void
su_version_of_release(int root_fd, const struct release_asset *release, struct su_version *ver)
{
	uint8_t kernel_sha[32];

	memset(ver, 0, sizeof(*ver));
	snprintf(ver->tag, sizeof(ver->tag), "%s", release->tag);
	snprintf(ver->published, sizeof(ver->published), "%s", release->published);
	ver->prerelease = release->prerelease;
	snprintf(ver->arch, sizeof(ver->arch), "x86_64");
	if (su_records_sha256_file(root_fd, "boot/vmunix", kernel_sha) == 0)
		su_records_hex(kernel_sha, ver->kernel_sha256);
}

static int
su_cmd_upgrade(int prereleases, int force, int dry_run)
{
	int root_fd;
	int stage_fd;
	struct release_asset latest;
	struct su_version cur;
	struct su_version next_ver;
	struct payload payload;
	struct installer_index index;
	char index_text[65536];
	struct su_stage_ctx ctx;
	struct su_prune_options prune_options;
	unsigned u;
	int err;

	root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	if (root_fd < 0)
		return 1;

	err = su_ensure_dirs(root_fd);
	if (err != 0) {
		fprintf(stderr, "sysinst: cannot create work dirs: %s\n", strerror(err));
		close(root_fd);
		return 1;
	}

	printf("STEP checking\n");
	fflush(stdout);
	err = su_query_latest_release(prereleases, &latest);
	if (err != 0) {
		fprintf(stderr, "sysinst: release check failed: %s\n", strerror(err));
		close(root_fd);
		return 1;
	}

	if (!force && su_version_read(root_fd, "var/db/sysinst/version", &cur) == 0 &&
	    strcmp(cur.tag, latest.tag) == 0) {
		printf("DONE up-to-date\n");
		printf("%s is already at %s\n", SYSINST_BASE_PKG, latest.tag);
		close(root_fd);
		return 0;
	}

	printf("STEP downloading %s\n", latest.tag);
	fflush(stdout);
	err = payload_download_with(stdout, -1, latest.tag, prereleases);
	if (err != 0) {
		fprintf(stderr, "sysinst: download failed: %s\n", strerror(err));
		syslog(LOG_ERR, "sysinst: download failed: %s", strerror(err));
		close(root_fd);
		return 1;
	}

	err = payload_load(&payload, &index, index_text, sizeof(index_text));
	if (err != 0) {
		fprintf(stderr, "sysinst: payload load failed: %s\n", strerror(err));
		syslog(LOG_ERR, "sysinst: payload load failed: %s", strerror(err));
		close(root_fd);
		return 1;
	}

	stage_fd = openat(root_fd, "var/db/sysinst/work/stage/tree", O_RDONLY | O_DIRECTORY);
	if (stage_fd < 0) {
		close(root_fd);
		return 1;
	}
	err = su_clear_dir_fd(stage_fd);
	if (err != 0) {
		fprintf(stderr, "sysinst: stage clean failed: %s\n", strerror(err));
		syslog(LOG_ERR, "sysinst: stage clean failed: %s", strerror(err));
		close(stage_fd);
		close(root_fd);
		return 1;
	}

	memset(&ctx, 0, sizeof(ctx));
	ctx.root_fd = root_fd;
	ctx.dry_run = dry_run;

	printf("STEP staging\n");
	fflush(stdout);
	for (u = 0U; u < index.unit_count; u++) {
		char member_name[PAYLOAD_NAME_MAX];
		const struct payload_member *m;
		int ufd;
		uint8_t *gz = NULL;
		size_t gz_len = 0U;
		uint8_t *tar = NULL;
		size_t tar_len = 0U;
		uint64_t limit = index.unit[u].bytes + (uint64_t)index.unit[u].entries * 1024ULL + 4096ULL;

		snprintf(member_name, sizeof(member_name), "units/%s.tar.gz", index.unit[u].name);
		if (payload_find(&payload, member_name, &m) != 0)
			continue;
		err = payload_open(&payload, member_name, m->bytes, &ufd);
		if (err != 0)
			break;
		err = unpack_read_whole(ufd, m->bytes, index.unit[u].sha256, &gz, &gz_len);
		close(ufd);
		if (err != 0)
			break;
		err = unpack_gunzip(gz, gz_len, limit, &tar, &tar_len);
		free(gz);
		if (err != 0)
			break;
		err = unpack_tar(stage_fd, tar, tar_len, &index, u, su_on_unpacked_entry, &ctx);
		free(tar);
		if (err != 0)
			break;
	}
	close(stage_fd);

	if (err != 0) {
		fprintf(stderr, "sysinst: stage failed: %s\n", strerror(err));
		syslog(LOG_ERR, "sysinst: stage failed: %s", strerror(err));
		free(ctx.ops);
		close(root_fd);
		return 1;
	}

	if (dry_run) {
		printf("DRY-RUN %zu operations planned\n", ctx.count);
		free(ctx.ops);
		close(root_fd);
		return 0;
	}

	printf("STEP applying\n");
	fflush(stdout);
	err = su_switch_write_journal(root_fd, "var/db/sysinst/work/journal", ctx.ops, ctx.count);
	if (err == 0)
		err = su_switch_run(root_fd, ctx.ops, ctx.count);
	free(ctx.ops);
	if (err != 0) {
		fprintf(stderr, "sysinst: apply failed: %s\n", strerror(err));
		syslog(LOG_ERR, "sysinst: apply failed: %s", strerror(err));
		close(root_fd);
		return 1;
	}

	/* Extract boot/vmunix from payload if present and apply with .old backup. */
	err = su_apply_boot_kernel(root_fd, &payload, &index);
	if (err != 0) {
		close(root_fd);
		return 1;
	}

	su_version_of_release(root_fd, &latest, &next_ver);
	(void)su_version_write(root_fd, "var/db/sysinst/version", &next_ver);
	(void)su_records_write_unit_version(root_fd, SYSINST_BASE_PKG, latest.tag);
	(void)unlinkat(root_fd, "var/db/sysinst/work/journal", 0);
	(void)unlinkat(root_fd, "var/db/sysinst/work/stage/vmunix", 0);
	su_clear_stage_tree(root_fd);
	sync();

	/*
	 * Removes the old copies of the files that the new release moved, using
	 * the list that came with it.  A failure is reported by the pass itself
	 * and does not undo the upgrade; the next boot looks again.
	 */
	printf("STEP pruning\n");
	fflush(stdout);
	memset(&prune_options, 0, sizeof(prune_options));
	prune_options.root = "";
	prune_options.force = 1;
	(void)su_prune_moved(&prune_options);
	sync();

	printf("DONE reboot-required\n");
	printf("Upgrade complete (%s). Please reboot to run the new kernel.\n", latest.tag);
	fflush(stdout);
	close(root_fd);
	return 0;
}

static int
su_cmd_resume(void)
{
	int root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	int err;

	if (root_fd < 0)
		return 1;
	err = su_switch_resume(root_fd, "var/db/sysinst/work/journal");
	close(root_fd);
	if (err != 0) {
		fprintf(stderr, "sysinst: resume failed: %s\n", strerror(err));
		return 1;
	}
	return 0;
}

static int
su_cmd_kernel(const char *sub)
{
	int root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
	uint8_t sha[32];
	char hex[65];

	if (root_fd < 0)
		return 1;
	if (sub != NULL && strcmp(sub, "previous") == 0) {
		int err = su_kernel_swap_previous(root_fd);
		close(root_fd);
		if (err != 0) {
			fprintf(stderr, "sysinst: kernel swap failed: %s\n", strerror(err));
			return 1;
		}
		printf("Swapped /boot/vmunix with /boot/vmunix.old. Reboot to use it.\n");
		return 0;
	}
	if (su_records_sha256_file(root_fd, "boot/vmunix", sha) == 0) {
		su_records_hex(sha, hex);
		printf("current: /boot/vmunix sha256=%s\n", hex);
	}
	if (su_records_sha256_file(root_fd, "boot/vmunix.old", sha) == 0) {
		su_records_hex(sha, hex);
		printf("previous: /boot/vmunix.old sha256=%s\n", hex);
	} else {
		printf("previous: none\n");
	}
	close(root_fd);
	return 0;
}

/*
 * What the options before a command said.
 *
 * -r and -c come before the command and are read once; a command that works
 * only on the running system refuses them.
 */
struct su_options {
	/* The root given with -r, or NULL. */
	const char *root;

	/* The settings file given with -c, or NULL. */
	const char *settings;
};

static int su_read_options(int argc, char **argv, struct su_options *options, int *first);
static int su_refuse_options(const char *command, const struct su_options *options);
static int su_refuse_environment(const char *command);
static int su_start_writer(int *lock_fd);
static int su_start_package_lock(const struct su_options *options, int *lock_fd);
static int su_main_update(const struct su_options *options, int argc, char **argv);
static int su_main_list(const struct su_options *options, int argc, char **argv);
static int su_main_upgrade(const struct su_options *options, int argc, char **argv);
static int su_main_clean(const struct su_options *options, int argc);
static int su_main_resume(const struct su_options *options, int argc, char **argv);
static int su_main_kernel(const struct su_options *options, int argc, char **argv);
static int su_main_package(const struct su_options *options, int argc, char **argv);

int
main(int argc, char **argv)
{
	struct su_options options;
	const char *command;
	int first;
	int error;

	/* Reads -r and -c, which come before the command. */
	error = su_read_options(argc, argv, &options, &first);
	if (error != 0) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}

	/* A command is required. */
	if (first >= argc) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}
	command = argv[first];

	/* prune-moved takes its own -r, after the command, and the administrator and the lock itself. */
	if (strcmp(command, "prune-moved") == 0) {
		if (su_refuse_options(command, &options) != 0)
			return SU_EXIT_USAGE;
		return su_prune_main(argc - first, argv + first);
	}

	/* The commands of the base system and the ones that look at both. */
	if (strcmp(command, "update") == 0)
		return su_main_update(&options, argc - first, argv + first);
	if (strcmp(command, "list") == 0)
		return su_main_list(&options, argc - first, argv + first);
	if (strcmp(command, "upgrade") == 0)
		return su_main_upgrade(&options, argc - first, argv + first);
	if (strcmp(command, "clean") == 0)
		return su_main_clean(&options, argc - first);
	if (strcmp(command, "resume") == 0)
		return su_main_resume(&options, argc - first, argv + first);
	if (strcmp(command, "kernel") == 0)
		return su_main_kernel(&options, argc - first, argv + first);

	/* Any other command is a package command, or is not a command. */
	if (!pkgcmd_is_command(command)) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}
	return su_main_package(&options, argc - first, argv + first);
}

/*
 * Reads the options that come before the command: -r ROOT and -c CONF, apart
 * or joined to their values, up to a "--" or the first word that is not an
 * option.  first is the index of the command.  Returns EINVAL for another
 * option or an option without its value.
 */
static int
su_read_options(
	int argc,
	char **argv,
	struct su_options *options,
	int *first)
{
	int i;

	/* Nothing was given yet. */
	options->root = NULL;
	options->settings = NULL;

	/* Each argument that starts with a dash. */
	i = 1;
	while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
		if (strcmp(argv[i], "--") == 0) {
			i++;
			break;
		}
		if (strcmp(argv[i], "-r") == 0 || strcmp(argv[i], "-c") == 0) {
			if (i + 1 >= argc)
				return EINVAL;
			if (argv[i][1] == 'r')
				options->root = argv[i + 1];
			else
				options->settings = argv[i + 1];
			i += 2;
			continue;
		}
		if (argv[i][1] == 'r') {
			options->root = argv[i] + 2;
			i++;
			continue;
		}
		if (argv[i][1] == 'c') {
			options->settings = argv[i] + 2;
			i++;
			continue;
		}
		return EINVAL;
	}

	/* The command comes next. */
	*first = i;

	/* Succeeded: the options are read. */
	return 0;
}

/*
 * Refuses -r and -c for a command that works on the running system alone.
 * Says so and returns EINVAL when either was given.
 */
static int
su_refuse_options(
	const char *command,
	const struct su_options *options)
{
	/* The running system has no other root, and its settings are its own. */
	if (options->root != NULL || options->settings != NULL) {
		fprintf(stderr, "sysinst: %s works on the running system and takes no -r or -c\n", command);
		return EINVAL;
	}

	/* Succeeded: no option is in the way. */
	return 0;
}

/*
 * Refuses PKG_ROOT in the environment for a command of the base system: the
 * base system and the packages are not put under different roots.  Says so
 * and returns EINVAL when it is set.
 */
static int
su_refuse_environment(
	const char *command)
{
	const char *environment;

	/* The variable names a root for the packages only. */
	environment = getenv("PKG_ROOT");
	if (environment != NULL && environment[0] != '\0') {
		fprintf(stderr, "sysinst: %s works on the running system and takes no PKG_ROOT\n", command);
		return EINVAL;
	}

	/* Succeeded: the environment is clean. */
	return 0;
}

/*
 * Makes the process the administrator and takes the lock, for a command of the
 * base system that changes it.  Returns 0 with the lock descriptor, or the
 * exit value of the command (1 or 4) after saying why.
 */
static int
su_start_writer(
	int *lock_fd)
{
	int error;

	/* The administrator. */
	error = su_become_root();
	if (error != 0)
		return SU_EXIT_FAIL;

	/* The lock. */
	*lock_fd = su_take_lock();
	if (*lock_fd == -1) {
		fprintf(stderr, "sysinst: another instance is running\n");
		return SU_EXIT_BUSY;
	}
	if (*lock_fd < 0) {
		fprintf(stderr, "sysinst: the lock could not be taken: %s\n", strerror(errno));
		return SU_EXIT_FAIL;
	}

	/* Succeeded: the command may go on. */
	return 0;
}

/*
 * Takes the lock for a package command that changes the running system, or
 * that writes the INDEX where an administrator keeps it.
 *
 * Nothing is taken for a root named with -r or PKG_ROOT (the caller is its
 * only writer), and nothing for a user other than root, who is refused later.
 * Returns 0 (the descriptor is -1 when nothing was taken), or 4 when another
 * sysinst has the lock, or 1.
 */
static int
su_start_package_lock(
	const struct su_options *options,
	int *lock_fd)
{
	/* No lock was taken yet. */
	*lock_fd = -1;

	/* A named root, or a user who may not write the system. */
	if (su_root_given(options->root))
		return 0;
	if (geteuid() != 0)
		return 0;

	/* The lock. */
	*lock_fd = su_take_lock();
	if (*lock_fd == -1) {
		fprintf(stderr, "sysinst: another instance is running\n");
		return SU_EXIT_BUSY;
	}
	if (*lock_fd < 0) {
		fprintf(stderr, "sysinst: the lock could not be taken: %s\n", strerror(errno));
		return SU_EXIT_FAIL;
	}

	/* Succeeded: the lock is held. */
	return 0;
}

/* update: fetches the releases and the INDEX. */
static int
su_main_update(
	const struct su_options *options,
	int argc,
	char **argv)
{
	int lock_fd;
	int status;

	/* No option or operand, and no root of the packages. */
	if (argc != 1) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}
	if (su_refuse_options(argv[0], options) != 0 || su_refuse_environment(argv[0]) != 0)
		return SU_EXIT_USAGE;

	/* The administrator and the lock. */
	status = su_start_writer(&lock_fd);
	if (status != 0)
		return status;

	/* Fetches. */
	status = su_cmd_update();
	close(lock_fd);
	return status;
}

/* list [-u]: the base system and the packages. */
static int
su_main_list(
	const struct su_options *options,
	int argc,
	char **argv)
{
	int sync;
	int lock_fd;
	int status;

	/* Only -u is an option, and there is no operand. */
	sync = 0;
	if (argc == 2 && strcmp(argv[1], "-u") == 0) {
		sync = 1;
	} else if (argc != 1) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}

	/* An administrator's synchronisation writes the cache: the lock. */
	lock_fd = -1;
	if (sync) {
		status = su_start_package_lock(options, &lock_fd);
		if (status != 0)
			return status;
	}

	/* Lists. */
	status = su_cmd_list(options->root, options->settings, sync);
	if (lock_fd >= 0)
		close(lock_fd);
	return status;
}

/*
 * upgrade: the base system, or one package.
 *
 *   upgrade [kernel|rootfs] [-p [VERSION]] [-f] [-n]
 *   upgrade [-f] NAME
 *
 * The operand may come before the options or after them; the word after -p
 * is its version unless it starts with a dash, so a name that follows -p
 * directly is read as a version.
 */
static int
su_main_upgrade(
	const struct su_options *options,
	int argc,
	char **argv)
{
	const char *operand;
	const char *version;
	char *package_argv[4];
	int prereleases;
	int force;
	int dry_run;
	int lock_fd;
	int status;
	int count;
	int i;

	/* Reads the options and the operand. */
	operand = NULL;
	version = NULL;
	prereleases = 0;
	force = 0;
	dry_run = 0;
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-p") == 0) {
			prereleases = 1;
			if (i + 1 < argc && argv[i + 1][0] != '-') {
				i++;
				version = argv[i];
			}
		} else if (strcmp(argv[i], "-f") == 0) {
			force = 1;
		} else if (strcmp(argv[i], "-n") == 0) {
			dry_run = 1;
		} else if (argv[i][0] == '-' || operand != NULL) {
			sysinst_usage();
			return SU_EXIT_USAGE;
		} else {
			operand = argv[i];
		}
	}

	/* A package: only -f, and under any root. */
	if (operand != NULL && !su_base_is_part(operand)) {
		if (prereleases || dry_run) {
			fprintf(stderr, "sysinst: upgrade of a package takes no -p or -n\n");
			return SU_EXIT_USAGE;
		}
		count = 0;
		package_argv[count++] = argv[0];
		if (force)
			package_argv[count++] = (char *)"-f";
		package_argv[count++] = (char *)operand;
		package_argv[count] = NULL;
		status = su_start_package_lock(options, &lock_fd);
		if (status != 0)
			return status;
		status = pkgcmd_run(su_package_root(options->root), options->settings, count, package_argv);
		if (lock_fd >= 0)
			close(lock_fd);
		return status;
	}

	/* The base system: the running system alone. */
	if (su_refuse_options(argv[0], options) != 0 || su_refuse_environment(argv[0]) != 0)
		return SU_EXIT_USAGE;

	/* The administrator and the lock. */
	status = su_start_writer(&lock_fd);
	if (status != 0)
		return status;

	/* A release named by its version is not taken yet. */
	if (version != NULL) {
		fprintf(stderr, "sysinst: upgrade -p with a version is not available yet\n");
		close(lock_fd);
		return SU_EXIT_FAIL;
	}

	/* The kernel and the root file system come in one tarball for now, so each form takes both. */
	status = su_cmd_upgrade(prereleases, force, dry_run);
	close(lock_fd);
	return status;
}

/* clean: removes what was downloaded. */
static int
su_main_clean(
	const struct su_options *options,
	int argc)
{
	int lock_fd;
	int status;

	/* No option or operand. */
	if (argc != 1) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}

	/* The lock, when the running system is the one cleaned. */
	status = su_start_package_lock(options, &lock_fd);
	if (status != 0)
		return status;

	/* Cleans. */
	status = su_cmd_clean(options->root, options->settings);
	if (lock_fd >= 0)
		close(lock_fd);
	return status;
}

/* resume: finishes an interrupted upgrade. */
static int
su_main_resume(
	const struct su_options *options,
	int argc,
	char **argv)
{
	int lock_fd;
	int status;

	/* No option or operand, and the running system alone. */
	if (argc != 1) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}
	if (su_refuse_options(argv[0], options) != 0 || su_refuse_environment(argv[0]) != 0)
		return SU_EXIT_USAGE;

	/* The administrator and the lock. */
	status = su_start_writer(&lock_fd);
	if (status != 0)
		return status;

	/* Resumes. */
	status = su_cmd_resume();
	close(lock_fd);
	return status;
}

/* kernel status|previous: shows the kernels, or goes back to the previous one. */
static int
su_main_kernel(
	const struct su_options *options,
	int argc,
	char **argv)
{
	const char *sub;
	int lock_fd;
	int status;

	/* The running system alone. */
	if (argc > 2) {
		sysinst_usage();
		return SU_EXIT_USAGE;
	}
	if (su_refuse_options(argv[0], options) != 0 || su_refuse_environment(argv[0]) != 0)
		return SU_EXIT_USAGE;

	/* Without a word, the kernels are shown. */
	sub = "status";
	if (argc == 2)
		sub = argv[1];

	/* Anyone may look, and nothing is locked. */
	if (strcmp(sub, "status") == 0)
		return su_cmd_kernel("status");

	/* Going back to the previous kernel changes the system. */
	if (strcmp(sub, "previous") == 0) {
		status = su_start_writer(&lock_fd);
		if (status != 0)
			return status;
		status = su_cmd_kernel("previous");
		close(lock_fd);
		return status;
	}

	/* Any other word is no command. */
	sysinst_usage();
	return SU_EXIT_USAGE;
}

/*
 * A package command: install, uninstall, search, info, which, verify.
 *
 * pkgcmd checks the rest of the command line.  The lock is taken for what
 * changes the running system, and for the search of an administrator, which
 * keeps the INDEX it fetches.
 */
static int
su_main_package(
	const struct su_options *options,
	int argc,
	char **argv)
{
	int lock_fd;
	int status;
	int locks;

	/* Which commands write to the running system, or to the cache an administrator keeps. */
	locks = 0;
	if (strcmp(argv[0], "install") == 0 || strcmp(argv[0], "uninstall") == 0 || strcmp(argv[0], "search") == 0)
		locks = 1;

	/* Takes the lock. */
	lock_fd = -1;
	if (locks) {
		status = su_start_package_lock(options, &lock_fd);
		if (status != 0)
			return status;
	}

	/* Runs the command. */
	status = pkgcmd_run(su_package_root(options->root), options->settings, argc, argv);
	if (lock_fd >= 0)
		close(lock_fd);
	return status;
}
