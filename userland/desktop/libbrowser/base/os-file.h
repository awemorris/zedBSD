/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files of the operating-system layer: whole-file reading and writing,
 * replacing a file so a reader sees the old or the new bytes and never a
 * mixture, removing, directories, the absolute and current paths, the
 * mapping between a local path and a file: URL, and a lock one process
 * holds on a directory.
 *
 * os-file-posix.c and os-file-win32.c implement it; the conventions are
 * those of os.h.  Results that grow (file contents, paths) are appended to
 * a struct wb_buffer of base.h, which keeps a NUL after its bytes; on
 * failure a function leaves the buffer's length as it found it (the
 * capacity may have grown).
 */

#ifndef KEILAND_BROWSER_OS_FILE_H
#define KEILAND_BROWSER_OS_FILE_H

#include "base/base.h"
#include "base/os.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/*
 * A lock held on a directory by this process (a POSIX descriptor with
 * flock, or a Windows handle with LockFileEx, behind an opaque type).
 * wb_os_lock_open creates it and wb_os_lock_close releases and frees it;
 * the system also releases it when the process ends, however it ends.
 */
struct wb_os_lock;

/*
 * Called once for each name wb_os_list finds.
 *
 * context: the caller's pointer.
 * name:    the entry's name, UTF-8, NUL-terminated, never "." or "..";
 *          valid only during the call.
 * Returns 0 to go on, or an errno value to stop; wb_os_list then returns it.
 */
typedef int (*wb_os_list_each)(void *context, const char *name);

/*
 * Appends the whole contents of a file to buffer.
 *
 * path:   the file; not NULL, not empty.
 * buffer: an initialized buffer; the bytes are appended after its current
 *         length and a NUL is kept after them (the NUL is not counted).
 * Returns 0, EINVAL (an argument NULL or path empty), ENOENT, EACCES,
 * EISDIR (path names a directory), EBUSY (Windows: another process holds
 * it without sharing reads), EILSEQ, ENAMETOOLONG, ENOMEM, EIO.
 * The file is read in binary (Windows: no CR-LF translation); a read cut
 * by a signal is retried.  Windows opens it with FILE_SHARE_READ |
 * FILE_SHARE_WRITE | FILE_SHARE_DELETE, so a reader never blocks
 * wb_os_file_replace of the same path.
 */
int wb_os_file_read(const char *path, struct wb_buffer *buffer);

/*
 * Appends the whole contents of a regular file to buffer, for a file the
 * person chose: whatever else the path names (a directory, a pipe, a device)
 * is refused without waiting for it.
 *
 * limit:       the most bytes taken.
 * modified_ms: receives when the file was last changed, in milliseconds
 *              since 1970 (may be NULL).
 * Returns 0, EFBIG (longer than limit, also when it grew meanwhile), EINVAL
 * (an argument NULL, path empty, or not a regular file), or the errors of
 * wb_os_file_read; the path need not be UTF-8 on POSIX.  A failure leaves
 * the buffer's length as it was.  Windows: ENOTSUP.
 */
int wb_os_file_read_regular(const char *path, size_t limit, struct wb_buffer *buffer, int64_t *modified_ms);

/* What a path names: a regular file (through a symbolic link too), a directory itself, or anything else (a link to a directory, a device, a pipe). */
#define WB_OS_FILE_OTHER	0
#define WB_OS_FILE_REGULAR	1
#define WB_OS_FILE_DIRECTORY	2

/*
 * Tells which it is (a link that reaches nothing is something else).  The path
 * need not be UTF-8 on POSIX.  Returns 0, EINVAL, ENOENT, EACCES,
 * ENAMETOOLONG or EIO.  Windows: ENOTSUP.
 */
int wb_os_file_kind(const char *path, int *kind);

/*
 * Maps the whole contents of a file for reading, without copying them.
 *
 * path:   the file; not NULL, not empty.
 * data:   receives the first byte; the pages are read-only and are read
 *         from the file as they are touched.
 * length: receives the file's size.
 * Returns 0, EINVAL (an argument NULL or path empty, the file empty or not
 * a regular file), EISDIR, or the other errors of wb_os_file_read.  A
 * process that reads a file another one shortens meanwhile is killed, so
 * map only the system's own data (an installed font).
 */
int wb_os_file_map(const char *path, void **data, size_t *length);

/*
 * Releases what wb_os_file_map gave (data and length as it gave them; a
 * NULL data does nothing).
 */
void wb_os_file_unmap(void *data, size_t length);

/*
 * Creates or empties a file and writes length bytes to it.
 *
 * path:   not NULL, not empty.  Its directory must exist.
 * bytes:  length bytes; may be NULL only when length is 0.
 * Returns 0, EINVAL, ENOENT (the directory is missing), EACCES, EISDIR,
 * EBUSY, ENOSPC, EILSEQ, ENAMETOOLONG, ENOMEM, EIO.  A failure part way
 * leaves the file with unspecified contents (use wb_os_file_replace when
 * that matters).  Binary; POSIX creates it with mode 0644 (the umask
 * applies).
 */
int wb_os_file_write(const char *path, const void *bytes, size_t length);

/*
 * Replaces a file's contents as one step: writes the bytes to a new file
 * in the same directory, flushes it to the disk, then renames it over path.
 * A reader, or the file after a crash, holds either the old or the new
 * contents in full.
 *
 * path, bytes, length: as wb_os_file_write.
 * The temporary file is named path followed by ".tmp" and a decimal
 * number unique within the process (a counter) and the process ID, and is
 * removed again when any step fails.
 * Returns the errors of wb_os_file_write.  Windows: the rename is
 * MoveFileExW with MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH; when
 * it fails with EACCES or EBUSY (another program, such as a virus scanner,
 * holds path for a moment) it is retried up to 5 more times, 20 ms apart,
 * before the error is returned.  POSIX: fsync then rename; the new file has
 * mode 0600 (records such as cookies are private to the user).
 */
int wb_os_file_replace(const char *path, const void *bytes, size_t length);

/*
 * Gives a file another name in the same directory, replacing the file that
 * holds that name.
 *
 * from, to: not NULL, not empty.  Both are in the same directory.
 * Returns 0, EINVAL, ENOENT (from is missing), EACCES, EISDIR (to is a
 * directory), EBUSY, ENOSPC, EILSEQ, ENAMETOOLONG, ENOMEM, EIO.  A failure
 * leaves both names as they were.  POSIX: rename.  Windows: MoveFileExW
 * with MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH, retried as
 * wb_os_file_replace retries its move.
 */
int wb_os_file_move(const char *from, const char *to);

/*
 * Flushes a directory to the disk, so a file renamed into it, or a directory
 * made in it, is still there after a power loss (wb_os_file_replace flushes
 * the file's bytes, not the directory's entry).
 *
 * path: an existing directory; not NULL, not empty.
 * Returns 0, EINVAL, ENOENT, EACCES, EILSEQ, ENAMETOOLONG, ENOSPC, EIO.
 * POSIX: open and fsync; a file system that cannot flush a directory
 * (fsync's EINVAL, ENOTSUP or EOPNOTSUPP) is taken as flushed, and counted
 * in wb_os_directory_sync_ignored.  Windows: 0 (the replace's move is
 * written through).
 */
int wb_os_directory_sync(const char *path);

/*
 * How often wb_os_directory_sync took a directory as flushed because its file
 * system cannot flush one; for the tests, which expect 0 on the usual file
 * systems.
 */
unsigned long wb_os_directory_sync_ignored(void);

/*
 * Reports how many bytes this user may still write on the file system of a
 * path.
 *
 * path:       an existing file or directory; not NULL, not empty.
 * free_bytes: receives them (0 on failure), at most UINT64_MAX.
 * Returns 0, EINVAL, ENOENT, EACCES, EILSEQ, ENAMETOOLONG, ENOMEM, EIO.
 * POSIX: statvfs, f_bavail times f_frsize.  Windows: GetDiskFreeSpaceExW's
 * bytes free to the caller.
 */
int wb_os_file_space(const char *path, uint64_t *free_bytes);

/*
 * Removes a file (not a directory).
 *
 * Returns 0, EINVAL, ENOENT (nothing to remove), EACCES, EISDIR, EBUSY,
 * EILSEQ, ENAMETOOLONG, EIO.
 */
int wb_os_file_remove(const char *path);

/*
 * Creates a directory and every missing directory above it.
 *
 * path: not NULL, not empty.  A trailing separator is allowed.
 * Returns 0 (also when the directory exists already), EINVAL, ENOTDIR (a
 * part of path, or path itself, exists and is not a directory), EACCES,
 * ENOSPC, EILSEQ, ENAMETOOLONG, ENOMEM, EIO.  POSIX creates with mode 0700
 * (the storage directories are private to the user).  Windows tells a
 * file in the way from a missing parent with GetFileAttributesW (its
 * CreateDirectoryW reports ERROR_PATH_NOT_FOUND or ERROR_ALREADY_EXISTS for
 * both).
 */
int wb_os_make_directories(const char *path);

/*
 * Creates one directory that is the caller's alone: the name must not be
 * there yet, not even as a symbolic link.
 *
 * path: not NULL, not empty.  Its parent must exist.
 * Returns 0, EINVAL, EEXIST (the name is there, whatever it names), ENOENT
 * (the parent is missing), EACCES, ENOSPC, EILSEQ, ENAMETOOLONG, ENOMEM,
 * EIO.  POSIX: mkdir with mode 0700.  Windows: CreateDirectoryW, with the
 * parent's access list.
 */
int wb_os_make_private_directory(const char *path);

/*
 * Creates a file that is not there yet and opens it for writing.
 *
 * path: not NULL, not empty.  Its directory must exist.
 * file: receives the stream, which the caller closes with fclose; NULL on a
 *       failure.
 * Returns 0, EINVAL, EEXIST (the name is there, whatever it names: a
 * symbolic link is not followed), ENOENT (the directory is missing), EACCES,
 * ENOSPC, EILSEQ, ENAMETOOLONG, ENOMEM, EIO.  Binary, and not inherited by a
 * child process.  POSIX: O_CREAT | O_EXCL with mode 0600.  Windows: the C
 * library's exclusive mode ("x"), with the directory's access rights.
 */
int wb_os_file_create(const char *path, FILE **file);

/*
 * Calls each with every name in a directory, in no particular order.
 *
 * path:    the directory; not NULL, not empty.
 * each:    not NULL.
 * context: passed to each.
 * Returns 0 after the last name, the value each returned to stop, EINVAL,
 * ENOENT, ENOTDIR, EACCES, ENOMEM, EIO.  A name the system gives that is
 * not valid UTF-8 (POSIX) or UTF-16 (Windows) is skipped, not an error.
 * Entries added or removed during the walk may or may not be seen.
 */
int wb_os_list(const char *path, wb_os_list_each each, void *context);

/*
 * Appends the absolute form of path to buffer.
 *
 * POSIX: realpath (symbolic links resolved; the file must exist, ENOENT
 * otherwise).  Windows: GetFullPathNameW (resolved against the current
 * directory and drive, "." and ".." removed; existence is not checked).
 * Returns 0, EINVAL, ENOENT, EACCES, EILSEQ, ENAMETOOLONG, ENOMEM, EIO.
 */
int wb_os_full_path(const char *path, struct wb_buffer *buffer);

/*
 * Appends the current working directory to buffer, without a trailing
 * separator unless it is a root ("/" or "C:\\").
 *
 * Returns 0, EINVAL, ENOENT (the directory was removed), EACCES, EILSEQ,
 * ENAMETOOLONG, ENOMEM, EIO.
 */
int wb_os_current_directory(struct wb_buffer *buffer);

/*
 * Reports whether a path is an absolute local path of this system (the
 * test the engine makes before it treats a location as a file rather than
 * a URL).
 *
 * POSIX: path starts with '/'.  Windows: an ASCII letter, ':' and '\\' or
 * '/' ("C:\\x", "c:/x"), or two separators followed by a name ("\\\\srv\\x",
 * "//srv/x"); "X:" alone, "X:rest" and a single leading separator are not
 * absolute.  NULL and "" are not.
 * Returns 1 or 0.  Pure: it does not touch the file system.
 */
int wb_os_path_is_absolute(const char *path);

/*
 * Appends the local path a file: URL names.
 *
 * host: the URL's host, already decoded; NULL or "" for this machine.
 * path: the URL's path, percent-decoded (bytes, NUL-terminated); not NULL.
 * POSIX: an empty host gives path unchanged; any other host is ENOENT
 * (as the engine behaves today).
 * Windows:
 *  - empty host and a path "/X:" or "/X:/rest" or "/X|/rest" (X an ASCII
 *    letter): "X:\\rest" with every '/' turned into '\\' ("/X:" alone
 *    gives "X:\\");
 *  - empty host and any other path: ENOENT (no drive to resolve against);
 *  - a host: ENOENT, as on POSIX.  A file: URL naming another machine is
 *    not opened: on Windows it would be an SMB connection that sends the
 *    user's credentials to that machine, which a web page could ask for.
 * Returns 0, EINVAL (path or buffer NULL), ENOENT, ENOMEM.  The bytes are
 * not checked as UTF-8 here (the file functions do that when the path is
 * used).
 */
int wb_os_path_from_url(const char *host, const char *path, struct wb_buffer *buffer);

/*
 * Splits an absolute local path into the host and the path of its file:
 * URL, neither percent-encoded (the caller encodes).
 *
 * local: an absolute path; not NULL.
 * host:  receives the host: nothing appended for this machine, the server
 *        for a Windows UNC path.
 * path:  receives the URL path, starting with '/'.
 * POSIX: local must start with '/' (EINVAL otherwise); host gets nothing
 * and path gets local unchanged.
 * Windows: "X:\\rest" (or "X:/rest") gives path "/X:/rest" with every '\\'
 * turned into '/'; "\\\\server\\share\\rest" gives host "server" and path
 * "/share/rest"; a relative path, "X:rest" (relative to a drive) or a
 * "\\\\?\\" or "\\\\.\\" device path is EINVAL.
 * Returns 0, EINVAL, ENOMEM.  On failure neither buffer's length changes.
 * A UNC path's URL names another machine, which wb_os_path_from_url does
 * not open again.
 */
int wb_os_url_from_path(const char *local, struct wb_buffer *host, struct wb_buffer *path);

/*
 * Takes this process's lock on a directory, creating the lock file
 * "<directory>/lock" when it is missing.  The lock is advisory: it keeps a
 * second process using the same storage directory out, nothing else.
 *
 * directory: an existing directory; not NULL.
 * lock:      receives the lock, or NULL on failure.
 * Returns 0, EINVAL, ENOENT (no directory), EBUSY (another process holds
 * it; the call does not wait), EACCES, EILSEQ, ENAMETOOLONG, ENOMEM, EIO.
 * POSIX: open with O_CLOEXEC (creating with mode 0600) and
 * flock(LOCK_EX | LOCK_NB).  Windows:
 * CreateFileW with FILE_SHARE_READ | FILE_SHARE_WRITE, not inherited, and
 * LockFileEx(LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY) on its
 * first byte.  Taking the same directory twice in one process is EBUSY on
 * both systems (POSIX keeps a list of the directories it holds for this,
 * since flock on a second descriptor of the same process would succeed on
 * some systems).
 */
int wb_os_lock_open(const char *directory, struct wb_os_lock **lock);

/*
 * Releases a lock and frees it.  The lock file stays.  NULL does nothing.
 */
void wb_os_lock_close(struct wb_os_lock *lock);

#endif
