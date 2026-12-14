/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Path classification for atomic system upgrades.
 */

#include "sysinst.h"

#include <string.h>

static int
su_prefix_match(const char *path, const char *prefix)
{
	size_t len = strlen(prefix);

	if (strncmp(path, prefix, len) != 0)
		return 0;
	return path[len] == '\0' || path[len] == '/';
}

/*
 * The mode of a directory the system must have whatever its class: the
 * upgrade makes it when it is missing and gives it this mode.  Returns 0 for
 * a path that is not one.  (A path under var is the system's own to keep, so
 * the class's rule does not make it.)
 */
uint32_t
su_required_directory_mode(const char *rel_path)
{
	if (rel_path == NULL)
		return 0U;
	while (*rel_path == '/')
		rel_path++;
	if (strcmp(rel_path, "var/tmp") == 0 || strcmp(rel_path, "var/mail") == 0 ||
	    strcmp(rel_path, "shm") == 0)
		return 01777U;
	return 0U;
}

enum su_path_class
su_classify_path(const char *rel_path)
{
	static const char *const preserve_prefixes[] = {
		"home",
		"tmp",
		"var",
		"dev",
		"proc",
		"run",
		"mnt",
		"boot",
		"usr/local",
		"etc/passwd",
		"etc/group",
		"etc/shadow",
		"etc/fstab",
		"etc/rc.conf",
		"etc/ssh/sshd_config",
		"etc/keiland/autologin",
		"etc/installer-helper.conf"
	};
	static const char *const system_etc_prefixes[] = {
		"etc/ssl/cert.pem",
		"etc/keiland/admin.d",
		"etc/service.d",
		"etc/defaults"
	};
	size_t i;

	if (rel_path == NULL || rel_path[0] == '\0')
		return SU_CLASS_PRESERVE;

	while (*rel_path == '/')
		rel_path++;

	for (i = 0U; i < sizeof(preserve_prefixes) / sizeof(preserve_prefixes[0]); i++) {
		if (su_prefix_match(rel_path, preserve_prefixes[i]))
			return SU_CLASS_PRESERVE;
	}
	for (i = 0U; i < sizeof(system_etc_prefixes) / sizeof(system_etc_prefixes[0]); i++) {
		if (su_prefix_match(rel_path, system_etc_prefixes[i]))
			return SU_CLASS_SYSTEM_ETC;
	}
	if (su_prefix_match(rel_path, "etc"))
		return SU_CLASS_CONFIG_ETC;

	return SU_CLASS_USERLAND;
}

int
su_classify_etc_modified(int root_fd, const char *rel_path, const uint8_t recorded_sha[32])
{
	uint8_t current_sha[32];

	if (su_records_sha256_file(root_fd, rel_path, current_sha) != 0)
		return 0;
	return memcmp(current_sha, recorded_sha, 32U) != 0;
}
