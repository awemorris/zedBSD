/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel functions overlayfs.c links against that the overlay lookup
 * path of tests/overlayfs-identity-evict-host-test.c must never reach.
 * They are apart from the test because the test includes overlayfs.c, whose
 * headers declare them with their real types.
 */
#include <stdio.h>
#include <stdlib.h>

/* Everything else the lookup path must never reach. */
#define NEVER(name) void name(void); void name(void) { fprintf(stderr, "unexpected %s\n", #name); abort(); }
NEVER(file_access_writable) NEVER(file_close) NEVER(file_fsync) NEVER(file_fsync_backend)
NEVER(file_open_resolved_caller) NEVER(file_pread) NEVER(file_pread_internal) NEVER(file_pwrite)
NEVER(file_pwrite_context) NEVER(file_pwrite_internal) NEVER(file_readdir) NEVER(filesystem_register)
NEVER(file_vm_inode) NEVER(inode_create) NEVER(inode_creation_prepare) NEVER(inode_creation_request_preserve)
NEVER(inode_dir_changed) NEVER(inode_getattr) NEVER(inode_mkdir) NEVER(inode_mknod) NEVER(inode_readlink)
NEVER(inode_rename) NEVER(inode_rmdir) NEVER(inode_setattr) NEVER(inode_symlink)
NEVER(inode_truncate_transaction) NEVER(inode_unlink) NEVER(mount_at) NEVER(mount_device_number)
NEVER(mount_statvfs) NEVER(mount_sync_backend) NEVER(mount_vfs_transaction_enter)
NEVER(mount_vfs_transaction_join) NEVER(mount_vfs_transaction_leave) NEVER(namecache_remove)
