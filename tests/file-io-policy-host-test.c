/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit test for the file I/O start policy in include/kern/file-io-policy.h.
 *
 * A descriptor opened only to execute (O_EXEC) must not be read by the user
 * (read, pread, mmap), but exec reads its image through the exec image
 * lease, which marks its reads FILE_IO_EXEC_IMAGE (BUG-815).  The mark needs
 * FILE_IO_VM_OBJECT and a read.  The access-mode predicates are the ones the
 * interface documents: reading is allowed by O_RDONLY and O_RDWR, writing by
 * O_WRONLY and O_RDWR.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE -Iinclude \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/file-io-policy-host-test.c -o <out> && <out>
 */

#include <stdio.h>

#include <kern/file-io-policy.h>

int
file_access_readable(int flags)
{
	return (flags & O_ACCMODE) == O_RDONLY || (flags & O_ACCMODE) == O_RDWR;
}

int
file_access_writable(int flags)
{
	return (flags & O_ACCMODE) == O_WRONLY || (flags & O_ACCMODE) == O_RDWR;
}

static int failures;

static void
expect(const char *name, int got, int want)
{
	if (got != want) {
		printf("FAIL: %s: got %d, expected %d\n", name, got, want);
		failures++;
	}
}

int
main(void)
{
	const unsigned lease = FILE_IO_VM_OBJECT | FILE_IO_EXEC_IMAGE;

	/* An exec image lease reads an O_EXEC file, with extra open flags too. */
	expect("exec image pread on O_EXEC", file_io_access_check(O_EXEC, 0, lease), 0);
	expect("exec image pread on O_EXEC|O_CLOEXEC",
	    file_io_access_check(O_EXEC | 0x100000, 0, lease), 0);
	expect("exec image with inode io owned on O_EXEC",
	    file_io_access_check(O_EXEC, 0, lease | FILE_IO_INODE_IO_OWNED), 0);

	/* A user read of an O_EXEC file is refused, with or without the content layer. */
	expect("plain pread on O_EXEC", file_io_access_check(O_EXEC, 0, 0), EBADF);
	expect("vm object pread on O_EXEC",
	    file_io_access_check(O_EXEC, 0, FILE_IO_VM_OBJECT), EBADF);
	expect("write on O_EXEC", file_io_access_check(O_EXEC, 1, 0), EBADF);

	/* The mark is a read through the content layer, nothing else. */
	expect("exec image without vm object on O_EXEC",
	    file_io_access_check(O_EXEC, 0, FILE_IO_EXEC_IMAGE), EINVAL);
	expect("exec image without vm object on O_RDONLY",
	    file_io_access_check(O_RDONLY, 0, FILE_IO_EXEC_IMAGE), EINVAL);
	expect("exec image write on O_EXEC", file_io_access_check(O_EXEC, 1, lease), EINVAL);
	expect("exec image write on O_RDWR", file_io_access_check(O_RDWR, 1, lease), EINVAL);

	/* The mark opens nothing but O_EXEC. */
	expect("exec image read on O_WRONLY", file_io_access_check(O_WRONLY, 0, lease), EBADF);

	/* Ordinary modes are unchanged. */
	expect("read on O_RDONLY", file_io_access_check(O_RDONLY, 0, 0), 0);
	expect("read on O_RDWR", file_io_access_check(O_RDWR, 0, 0), 0);
	expect("read on O_WRONLY", file_io_access_check(O_WRONLY, 0, 0), EBADF);
	expect("exec image read on O_RDONLY", file_io_access_check(O_RDONLY, 0, lease), 0);
	expect("write on O_WRONLY", file_io_access_check(O_WRONLY, 1, 0), 0);
	expect("write on O_RDWR", file_io_access_check(O_RDWR, 1, 0), 0);
	expect("write on O_RDONLY", file_io_access_check(O_RDONLY, 1, 0), EBADF);

	if (failures != 0) {
		printf("file-io-policy-host-test: %d failures\n", failures);
		return 1;
	}
	printf("file-io-policy-host-test: PASS\n");
	return 0;
}
