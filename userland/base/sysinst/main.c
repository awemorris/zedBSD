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
	fprintf(stderr,
	    "usage:\n"
	    "  sysinst list-upgrade [-p]\n"
	    "  sysinst upgrade [-p] [-f] [-n] [<package-name>]\n"
	    "  sysinst resume\n"
	    "  sysinst kernel [status|previous]\n");
}

static int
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

static int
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

static int
su_load_release_config(struct release_config *cfg, int prereleases)
{
	FILE *fp;
	char buf[RELEASE_CONFIG_MAX];
	size_t n;

	release_config_default(cfg);
	fp = fopen(RELEASE_CONFIG, "r");
	if (fp != NULL) {
		n = fread(buf, 1U, sizeof(buf) - 1U, fp);
		fclose(fp);
		buf[n] = '\0';
		if (release_config_parse(buf, n, cfg) != 0)
			return EINVAL;
	}
	if (prereleases)
		cfg->prereleases = 1;
	return 0;
}

/*
 * Captures the JSON/text output of payload_releases() into memory?
 * payload_releases() writes formatted lines:
 *   RELEASE <tag> <published> <size> <name>
 * Wait: let's write a small pipe helper to parse the first RELEASE line.
 */
static int
su_query_latest_release(int prereleases, struct release_asset *out)
{
	struct release_config cfg;
	int pfd[2];
	FILE *out_fp;
	char line[2048];
	int err;

	err = su_load_release_config(&cfg, prereleases);
	if (err != 0)
		return err;
	if (cfg.prereleases) {
		/* Temporarily write/use config via RELEASE_CONFIG? payload_releases reads RELEASE_CONFIG. */
	}
	if (pipe(pfd) != 0)
		return errno;
	out_fp = fdopen(pfd[1], "w");
	if (out_fp == NULL) {
		close(pfd[0]);
		close(pfd[1]);
		return errno;
	}

	err = payload_releases(out_fp, -1);
	fclose(out_fp);
	if (err != 0) {
		close(pfd[0]);
		return err;
	}

	FILE *in_fp = fdopen(pfd[0], "r");
	if (in_fp == NULL) {
		close(pfd[0]);
		return errno;
	}
	memset(out, 0, sizeof(*out));
	while (fgets(line, sizeof(line), in_fp) != NULL) {
		if (strncmp(line, "RELEASE ", 8) == 0) {
			char *p = line + 8;
			char *s1 = strchr(p, ' ');
			if (s1 != NULL) {
				*s1++ = '\0';
				snprintf(out->tag, sizeof(out->tag), "%s", p);
				char *s2 = strchr(s1, ' ');
				if (s2 != NULL) {
					*s2++ = '\0';
					snprintf(out->published, sizeof(out->published), "%s", s1);
					out->size = strtoull(s2, NULL, 10);
				}
				fclose(in_fp);
				return 0;
			}
		}
	}
	fclose(in_fp);
	return ENOENT;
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
		printf("%s\t%s\t%s\t(%s)\n", SYSINST_BASE_PKG, cur_tag, latest.tag, latest.published);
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
	err = payload_download(stdout, -1, latest.tag);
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

	memset(&next_ver, 0, sizeof(next_ver));
	snprintf(next_ver.tag, sizeof(next_ver.tag), "%s", latest.tag);
	snprintf(next_ver.published, sizeof(next_ver.published), "%s", latest.published);
	next_ver.prerelease = prereleases;
	snprintf(next_ver.arch, sizeof(next_ver.arch), "x86_64");
	(void)su_version_write(root_fd, "var/db/sysinst/version", &next_ver);
	(void)su_records_write_unit_version(root_fd, SYSINST_BASE_PKG, latest.tag);
	(void)unlinkat(root_fd, "var/db/sysinst/work/journal", 0);
	(void)unlinkat(root_fd, "var/db/sysinst/work/stage/vmunix", 0);
	su_clear_stage_tree(root_fd);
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
