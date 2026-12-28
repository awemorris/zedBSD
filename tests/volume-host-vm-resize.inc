/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The part of the VM object layer a size change of a file goes through, for
 * the host tests of the volumes, which link no VM: a resize is published on
 * the inode while it runs, as vm_object_resize_begin() publishes it, so that
 * a file system sees the same state as it does on a kernel.  A test includes
 * this file after volume-host-harness.inc.
 */

#include <kern/vm-object.h>

/*
 * Whether a resize is published: set by a test.  Cleared, the file system
 * sees no resize under way, as on a file no VM object stands for.
 */
static int vm_resize_published;

/* Nothing of the VM holds a file's I/O, so there is nothing to wait for. */
int
vm_object_inode_io_wait(
	struct inode *inode)
{
	(void)inode;
	return 0;
}

/* A resize under way on the inode. */
int
vm_object_inode_resize_active(
	struct inode *inode)
{
	return inode->i_vm_resize_active != 0;
}

/*
 * Publishes a resize to size, unless the size stays as it is or the test
 * publishes none.
 */
int
vm_object_resize_begin(
	struct inode *inode,
	off_t size,
	struct vm_object_resize *resize)
{
	resize->inode = inode;
	resize->old_size = inode->i_size;
	resize->target_size = size;
	resize->generation = 0;
	resize->active = 0;
	resize->prepared = 0;
	if (!vm_resize_published || size == inode->i_size)
		return 0;
	inode->i_vm_resize_active = 1;
	resize->active = 1;
	return 0;
}

/* No page of the file is cached here, so there is nothing to write back. */
int
vm_object_resize_prepare(
	struct vm_object_resize *resize)
{
	if (!resize->active)
		return EINVAL;
	resize->prepared = 1;
	return 0;
}

/* Ends a published resize that was carried out. */
void
vm_object_resize_commit(
	struct vm_object_resize *resize,
	off_t size)
{
	(void)size;
	if (resize->active)
		resize->inode->i_vm_resize_active = 0;
	resize->active = 0;
}

/* Ends a published resize that was not carried out. */
void
vm_object_resize_abort(
	struct vm_object_resize *resize)
{
	if (resize->active)
		resize->inode->i_vm_resize_active = 0;
	resize->active = 0;
}

/* Changes a file's size as the VFS does: inside a resize transaction. */
static __inline int
vm_resize_truncate(
	struct inode *inode,
	off_t size)
{
	struct vm_object_resize resize;
	int published;
	int error;

	/* Publishes the resize, and makes the change under it. */
	published = vm_resize_published;
	vm_resize_published = 1;
	error = vm_object_resize_begin(inode, size, &resize);
	if (error == 0 && resize.active)
		error = vm_object_resize_prepare(&resize);
	if (error == 0)
		error = inode->i_op->truncate(inode, size);

	/* Ends it the way the change ended. */
	if (error == 0)
		vm_object_resize_commit(&resize, size);
	else
		vm_object_resize_abort(&resize);
	vm_resize_published = published;
	return error;
}

/*
 * Writes as write(2) does: a write that ends past the length of a regular file
 * is made inside a resize to its end.
 */
static __inline ssize_t
vm_resize_pwrite(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset)
{
	struct vm_object_resize resize;
	struct inode *inode;
	ssize_t written;
	off_t end;
	int published;
	int error;

	/* A write inside the file changes no length. */
	inode = file->f_inode;
	end = offset + (off_t)length;
	if (inode->i_type != INODE_REG || end <= inode->i_size)
		return file->f_ops->pwrite(file, buffer, length, offset);

	/* Publishes the resize, and writes under it. */
	published = vm_resize_published;
	vm_resize_published = 1;
	written = 0;
	error = vm_object_resize_begin(inode, end, &resize);
	if (error == 0 && resize.active)
		error = vm_object_resize_prepare(&resize);
	if (error == 0)
		written = file->f_ops->pwrite(file, buffer, length, offset);
	else
		written = -error;

	/* Ends it at the length the file has now. */
	if (written > 0)
		vm_object_resize_commit(&resize, inode->i_size);
	else
		vm_object_resize_abort(&resize);
	vm_resize_published = published;
	return written;
}

/*
 * Allocates a range as the page cache does for a delayed write: a range that
 * ends past the length is allocated inside a resize to its end.
 */
static __inline int
vm_resize_data_map(
	struct inode *inode,
	off_t offset,
	uint64_t length,
	unsigned how,
	const struct io_context *context,
	struct inode_data_extent *extent)
{
	struct vm_object_resize resize;
	off_t end;
	int published;
	int error;

	/* An allocation inside the file changes no length. */
	end = offset + (off_t)length;
	if (how != INODE_DATA_ALLOCATE || inode->i_type != INODE_REG || end <= inode->i_size)
		return inode->i_op->data_map(inode, offset, length, how, context, extent);

	/* Publishes the resize, and allocates under it. */
	published = vm_resize_published;
	vm_resize_published = 1;
	error = vm_object_resize_begin(inode, end, &resize);
	if (error == 0 && resize.active)
		error = vm_object_resize_prepare(&resize);
	if (error == 0)
		error = inode->i_op->data_map(inode, offset, length, how, context, extent);

	/* Ends it at the length the file has now. */
	if (error == 0)
		vm_object_resize_commit(&resize, inode->i_size);
	else
		vm_object_resize_abort(&resize);
	vm_resize_published = published;
	return error;
}
