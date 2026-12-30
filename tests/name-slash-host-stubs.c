/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel functions the sources of tests/name-slash-host-test.c link
 * against that no case of it may reach.  They are apart from the test
 * because the test includes syscall.c, whose headers declare them with their
 * real types.
 */

#include <stdio.h>
#include <stdlib.h>

/* Stops the run when a case reaches what it must not. */
#define NEVER(name) void name(void); void name(void) { fprintf(stderr, "unexpected %s\n", #name); abort(); }

NEVER(backing_mutation_begin_inode_claimed)
NEVER(cdev_file_can_seek)
NEVER(cdev_file_ops)
NEVER(cdev_file_read_never_waits)
NEVER(clock_ticks_ceil)
NEVER(copyin)
NEVER(copyin_pinned)
NEVER(copyout_pinned)
NEVER(fd_object_clear)
NEVER(fd_object_get)
NEVER(fd_object_put)
NEVER(file_async_forget)
NEVER(filedesc_get_file)
NEVER(hal_fatal)
NEVER(io_pool_borrow)
NEVER(io_pool_release)
NEVER(io_stats_record)
NEVER(kern_boot_parameters_value)
NEVER(kern_deadline_after)
NEVER(kern_malloc)
NEVER(kern_ptrace)
NEVER(kern_ticks_to_timespec)
NEVER(mount_child_shadows)
NEVER(mount_readdir_child)
NEVER(mutex_lock_interruptible)
NEVER(mutex_trylock)
NEVER(namecache_parent)
NEVER(packet_buf_alloc)
NEVER(packet_buf_append)
NEVER(packet_buf_free)
NEVER(pipe_file_is_pipe)
NEVER(poll_notify_object)
NEVER(poll_wait_object)
NEVER(posix_acl_check_access)
NEVER(process_wait_abort)
NEVER(process_wait_commit)
NEVER(process_wait_commit_usage)
NEVER(process_wait_select)
NEVER(process_wait_select_mask)
NEVER(record_lock_inode_destroy)
NEVER(resource_limit_current)
NEVER(resource_limit_get)
NEVER(resource_limit_set)
NEVER(sched_ticks)
NEVER(signal_pending_unblocked)
NEVER(signal_send_thread)
NEVER(signal_terminating_pending)
NEVER(socket_enqueue_packet_wait)
NEVER(socket_file_read_user)
NEVER(socket_file_takes_pinned)
NEVER(socket_file_takes_user_reads)
NEVER(socket_file_write_pinned)
NEVER(socket_from_file)
NEVER(socket_init_object)
NEVER(socket_poll_common)
NEVER(socket_ref)
NEVER(socket_release)
NEVER(socket_tryref)
NEVER(uaccess_pin)
NEVER(uaccess_pin_records)
NEVER(uaccess_unpin)
NEVER(user_range_check)
NEVER(waitq_sequence)
NEVER(waitq_sleep)
NEVER(waitq_wake_all)
NEVER(waitq_wake_one)
