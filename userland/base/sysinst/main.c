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

static void
su_usage(void)
{
	fputs("usage:\n", stderr);
	fputs(pkgcmd_usage_text, stderr);
	fprintf(stderr,
	    "  sysinst list-upgrade [-p]\n"
	    "  sysinst upgrade [-p] [-f] [-n] [<package-name>]\n"
	    "  sysinst resume\n"
	    "  sysinst kernel [status|previous]\n"
	    "  sysinst prune-moved [-b] [-f] [-n] [-q] [-r ROOT]\n"
	    "options:\n"
	    "  -p  offer pre-releases (nightly builds) too, as \"prereleases yes\" in\n"
	    "      /etc/installer-helper.conf does\n"
	    "  -f  upgrade even when the newest release is the one installed\n"
	    "  -n  stage the upgrade and report it without applying it\n"
	    "prune-moved removes the old copies of files that moved to another directory\n"
	    "(the list is /usr/share/zedbsd/moved-paths) and replaces the configuration\n"
	    "files that were never edited and name them with the release's copy (the\n"
	    "list is /usr/share/zedbsd/moved-configs), removes the files that earlier\n"
	    "releases had and this one does not, when they are still as installed (the\n"
	    "list is /usr/share/zedbsd/removed-files), and removes each .etc-new file\n"
	    "under /etc that equals its file:\n"
	    "  -b  boot service: log errors, never fail\n"
	    "  -f  scan even when the lists are the ones of the last pass\n"
	    "  -n  show what would be changed and change nothing\n"
	    "  -q  do not show the files changed\n"
	    "  -r  work on the system under ROOT\n");
}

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

int
su_take_lock(void)
{
	int fd;

	(void)mkdir("/run", 0755);
	fd = open(SYSINST_LOCK_FILE, O_WRONLY | O_CREAT | O_NOFOLLOW, 0600);
	if (fd < 0)
		return -1;
	if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
		close(fd);
		return -1;
	}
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

static int
su_cmd_list_upgrade(int prereleases)
{
	int root_fd;
	struct su_version cur;
	struct release_asset latest;
	int has_cur;
	int err;

	root_fd = open("/", O_RDONLY | O_DIRECTORY);
	if (root_fd < 0)
		return errno;

	has_cur = (su_version_read(root_fd, "var/db/sysinst/version", &cur) == 0);
	err = su_query_latest_release(prereleases, &latest);
	close(root_fd);

	if (err != 0) {
		fprintf(stderr, "sysinst: cannot check releases (%s)\n", strerror(err));
		return 1;
	}

	const char *cur_tag = has_cur && cur.tag[0] != '\0' ? cur.tag : "unknown";
	if (has_cur && strcmp(cur_tag, latest.tag) == 0) {
		printf("%s\t%s\tup to date\n", SYSINST_BASE_PKG, cur_tag);
	} else {
		printf("%s\t%s\t%s\t(%s)\n", SYSINST_BASE_PKG, cur_tag, latest.tag,
		    latest.published[0] != '\0' ? latest.published : "-");
	}
	fflush(stdout);
	return 0;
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
su_cmd_upgrade(int prereleases, int force, int dry_run, const char *pkg_name)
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

	if (pkg_name != NULL && strcmp(pkg_name, SYSINST_BASE_PKG) != 0) {
		fprintf(stderr, "sysinst: unknown or unsupported package '%s' (supported: %s)\n",
		    pkg_name, SYSINST_BASE_PKG);
		return 1;
	}

	root_fd = open("/", O_RDONLY | O_DIRECTORY);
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
	int root_fd = open("/", O_RDONLY | O_DIRECTORY);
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
	int root_fd = open("/", O_RDONLY | O_DIRECTORY);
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
 * Tells whether a name is one of sysinst's own commands (those that work on
 * the base system), which take no -r and -c before them.
 */
static int
su_is_base_command(const char *name)
{
	if (strcmp(name, "prune-moved") == 0)
		return 1;
	if (strcmp(name, "list-upgrade") == 0)
		return 1;
	if (strcmp(name, "upgrade") == 0)
		return 1;
	if (strcmp(name, "resume") == 0)
		return 1;
	if (strcmp(name, "kernel") == 0)
		return 1;
	return 0;
}

/*
 * Runs a package command: reads the -r and -c options that come before the
 * command and gives the command to pkgcmd.
 *
 * A name that is not a command of either kind, and a missing command, give
 * the usage and 2.
 */
static int
su_package_main(int argc, char **argv)
{
	const char *root = NULL;
	const char *settings = NULL;
	int i = 1;

	while (i < argc && argv[i][0] == '-' && argv[i][1] != '\0') {
		if (strcmp(argv[i], "--") == 0) {
			i++;
			break;
		}
		if (strcmp(argv[i], "-r") == 0 || strcmp(argv[i], "-c") == 0) {
			if (i + 1 >= argc) {
				su_usage();
				return 2;
			}
			if (argv[i][1] == 'r')
				root = argv[i + 1];
			else
				settings = argv[i + 1];
			i += 2;
			continue;
		}
		if (argv[i][1] == 'r') {
			root = argv[i] + 2;
			i++;
			continue;
		}
		if (argv[i][1] == 'c') {
			settings = argv[i] + 2;
			i++;
			continue;
		}
		su_usage();
		return 2;
	}

	/* The command must be a package command. */
	if (i >= argc || !pkgcmd_is_command(argv[i]) || strcmp(argv[i], "upgrade") == 0) {
		su_usage();
		return 2;
	}

	return pkgcmd_run(root, settings, argc - i, argv + i);
}

int
main(int argc, char **argv)
{
	int prereleases = 0;
	int force = 0;
	int dry_run = 0;
	int i;
	int lock_fd;
	int rc;

	if (argc < 2) {
		su_usage();
		return 2;
	}

	/* The package commands, with or without the options before the command, are pkgcmd's. */
	if (argv[1][0] == '-' && argv[1][1] != '\0')
		return su_package_main(argc, argv);
	if (!su_is_base_command(argv[1]))
		return su_package_main(argc, argv);

	/* prune-moved takes the administrator and the lock itself: -r works on a tree that is not the running system. */
	if (strcmp(argv[1], "prune-moved") == 0)
		return su_prune_main(argc - 1, argv + 1);

	lock_fd = -1;
	if (strcmp(argv[1], "list-upgrade") != 0) {
		if (su_become_root() != 0)
			return 1;

		lock_fd = su_take_lock();
		if (lock_fd < 0) {
			fprintf(stderr, "sysinst: another instance is running\n");
			return 4;
		}
	}

	for (i = 2; i < argc; i++) {
		if (strcmp(argv[i], "-p") == 0)
			prereleases = 1;
		else if (strcmp(argv[i], "-f") == 0)
			force = 1;
		else if (strcmp(argv[i], "-n") == 0)
			dry_run = 1;
		else
			break;
	}

	if (strcmp(argv[1], "list-upgrade") == 0) {
		rc = su_cmd_list_upgrade(prereleases);
	} else if (strcmp(argv[1], "upgrade") == 0) {
		const char *pkg = (i < argc) ? argv[i] : NULL;
		rc = su_cmd_upgrade(prereleases, force, dry_run, pkg);
	} else if (strcmp(argv[1], "resume") == 0) {
		rc = su_cmd_resume();
	} else if (strcmp(argv[1], "kernel") == 0) {
		rc = su_cmd_kernel((i < argc) ? argv[i] : NULL);
	} else {
		su_usage();
		rc = 2;
	}

	if (lock_fd >= 0)
		close(lock_fd);
	return rc;
}
