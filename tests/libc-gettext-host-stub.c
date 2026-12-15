/*
 * The fstat of tests/libc-gettext-host-test.sh.
 *
 * src/libc/locale-db.c asks fstat whether the locale record it opened is a
 * regular file.  The test builds it with the zedBSD headers, whose struct stat
 * is not the host's, so the script changes its fstat to zed_test_fstat, which
 * is this one: it answers that every file is a regular file.  The test does
 * not read locale records (a name it uses has none), so nothing more is
 * needed.  Built with the zedBSD headers.
 */

#include <sys/stat.h>

int zed_test_fstat(int descriptor, struct stat *status);

int
zed_test_fstat(int descriptor, struct stat *status)
{
	(void)descriptor;
	status->st_mode = S_IFREG;

	return 0;
}
