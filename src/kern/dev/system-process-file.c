/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Process open-file, mapping, and record-lock inspection for /dev/system.
 *
 * Each request walks one process's tables from a caller-supplied cursor,
 * retains the process's table references before verifying credentials, and
 * re-checks the target process's effective user identifier before publishing
 * the answer so a concurrent set-id exec cannot pair old privilege with new
 * tables.
 */

#include "kern/dev/system-process-file-logic.h"

#include "kern/cred.h"
#include "kern/fd-object.h"
#include "kern/file.h"
#include "kern/filedesc.h"
#include "kern/inode.h"
#include "kern/lock.h"
#include "kern/mount.h"
#include "kern/namei.h"
#include "kern/net/inet-socket.h"
#include "kern/net/socket.h"
#include "kern/net/tcp-socket.h"
#include "kern/path-buffer.h"
#include "kern/pipe.h"
#include "kern/process.h"
#include "kern/record-lock.h"
#include "kern/thread.h"
#include "kern/uaccess.h"
#include "kern/vmspace.h"
#include <kern/atomic.h>
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <uapi/netinet.h>
#include <uapi/socket.h>
#include <uapi/system.h>
#include <uapi/un.h>

_Static_assert(RECORD_LOCK_KIND_POSIX == KERN_SYSTEM_LOCK_POSIX,
    "POSIX lock kind constant must match UAPI");
_Static_assert(RECORD_LOCK_KIND_OFD == KERN_SYSTEM_LOCK_OFD,
    "OFD lock kind constant must match UAPI");
_Static_assert(RECORD_LOCK_KIND_FLOCK == KERN_SYSTEM_LOCK_FLOCK,
    "FLOCK lock kind constant must match UAPI");
_Static_assert(RECORD_LOCK_TYPE_READ == KERN_SYSTEM_LOCK_READ,
    "read lock type constant must match UAPI");
_Static_assert(RECORD_LOCK_TYPE_WRITE == KERN_SYSTEM_LOCK_WRITE,
    "write lock type constant must match UAPI");
_Static_assert(RECORD_LOCK_FLAG_WAITERS == KERN_SYSTEM_LOCK_WAITERS,
    "lock waiters flag constant must match UAPI");

/*
 * Retained state for probing one process-file cursor position.
 *
 * The probe callback retains whichever kernel object corresponds to the
 * matched slot so the caller formats it after leaving table locks.
 */
struct process_file_probe_context {
	struct cwdinfo *cwdi;
	struct filedesc *files;
	struct vmspace *vmspace;
	struct path path;
	struct fd_object object;
	unsigned fd_flags;
	struct file *mapped_file;
	uint64_t map_start;
	uint64_t map_end;
	uint32_t map_prot;
};

/*
 * Retained state for probing one process-lock cursor position.
 */
struct process_lock_probe_context {
	struct process *process;
	struct filedesc *files;
	struct file *file;
	struct record_lock_view view;
};

static int probe_process_file(void *context, uint32_t slot, int32_t index);
static int probe_process_lock(void *context, int32_t descriptor, uint32_t ordinal);
static struct cwdinfo *retain_process_cwdi(struct process *process);
static void retain_target_tables(struct process *process, struct cwdinfo **cwdi, struct filedesc **files, struct vmspace **vmspace);
static int target_euid_matches(struct process *process, uid_t expected);
static unsigned inode_kind(const struct inode *inode);
static int mount_is_external(const struct mount *mountp);
static void fill_inode_attributes(struct inode *inode, uint64_t *device, uint64_t *rdev, uint64_t *number, uint64_t *size, uint32_t *flags);
static void fill_path_text(struct cwdinfo *caller_cwdi, const struct path *target, char *destination, size_t capacity, uint32_t *flags);
static int64_t read_file_offset(struct file *file);
static unsigned translate_lock_summary(unsigned summary);
static void store_be32(uint8_t out[4], uint32_t value);
static void store_mapped_ipv4(uint8_t out[16], uint32_t value);
static void fill_socket_info(struct socket *socket, struct system_process_file *output);
static void fill_file_entry(struct process *target_process, struct cwdinfo *caller_cwdi, struct file *file, struct system_process_file *output);

/*
 * Returns the next open file, directory, or file mapping of a process.
 *
 * The caller supplies a cursor (START to begin) and receives the next live
 * entry in CWD, ROOT, DESCRIPTOR, MAPPED order, or ENOENT after the last.
 */
int
system_get_process_file(
	uintptr_t argument)
{
	struct system_process_file input;
	struct system_process_file output;
	struct process_file_probe_context probe;
	struct process *process;
	struct cwdinfo *caller_cwdi;
	struct ucred *caller_credential;
	struct ucred *target_credential;
	uid_t initial_euid;
	uint32_t next_slot;
	int32_t next_index;
	int error;
	int walk_error;

	/* Reads and validates the versioned query. */
	error = copyin(argument, &input, sizeof(input));
	if (error != 0)
		return error;
	if (input.version != KERN_SYSTEM_PROCESS_FILE_VERSION ||
	    input.struct_size != sizeof(input))
		return EINVAL;

	/* Ensures a calling process context is present. */
	if (curthread == NULL || curthread->proc == NULL)
		return ESRCH;

	/* Looks up the target process before acquiring its tables. */
	process = process_find_ref(input.pid);
	if (process == NULL)
		return ESRCH;

	/* Retains the target's tables before checking its credentials. */
	kern_memset(&probe, 0, sizeof(probe));
	path_init(&probe.path);
	fd_object_clear(&probe.object);
	retain_target_tables(process,
			     &probe.cwdi,
			     &probe.files,
			     &probe.vmspace);
	caller_cwdi = retain_process_cwdi(curthread->proc);

	/* Verifies that the caller may inspect this process. */
	caller_credential = cred_process_ref(curthread->proc);
	target_credential = cred_process_ref(process);
	if (caller_credential == NULL ||
	    target_credential == NULL ||
	    (caller_credential->euid != 0 &&
	     caller_credential->euid != target_credential->euid)) {
		if (target_credential != NULL)
			cred_release(target_credential);
		if (caller_credential != NULL)
			cred_release(caller_credential);
		if (caller_cwdi != NULL)
			cwdinfo_release(caller_cwdi);
		if (probe.vmspace != NULL)
			vmspace_put(probe.vmspace);
		if (probe.files != NULL)
			filedesc_destroy(probe.files);
		if (probe.cwdi != NULL)
			cwdinfo_release(probe.cwdi);
		process_release(process);
		return EACCES;
	}

	initial_euid = target_credential->euid;
	cred_release(target_credential);
	cred_release(caller_credential);

	/* Zero-initializes the entire response so no padding bytes leak. */
	kern_memset(&output, 0, sizeof(output));
	output.version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	output.struct_size = sizeof(output);
	output.pid = input.pid;
	output.offset = -1;

	/* Finds and retains the next entry after the caller's cursor. */
	next_slot = 0U;
	next_index = 0;
	walk_error = system_process_file_next_cursor(input.slot,
						   input.index,
						   KERN_OPEN_MAX,
						   SYSTEM_PROCESS_FILE_MAPPED_MAX,
						   probe_process_file,
						   &probe,
						   &next_slot,
						   &next_index);
	if (walk_error == 0) {
		output.slot = next_slot;
		output.index = next_index;

		/* Formats the retained directory, descriptor, or mapping. */
		if (next_slot == KERN_SYSTEM_PROCESS_FILE_CWD ||
		    next_slot == KERN_SYSTEM_PROCESS_FILE_ROOT) {
			output.kind = inode_kind(probe.path.p_inode);
			fill_inode_attributes(probe.path.p_inode,
					      &output.device,
					      &output.rdev,
					      &output.inode,
					      &output.size,
					      &output.flags);
			fill_path_text(caller_cwdi,
				       &probe.path,
				       output.path,
				       sizeof(output.path),
				       &output.flags);
			path_release(&probe.path);
		} else if (next_slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR) {
			if ((probe.fd_flags & FILEDESC_CLOEXEC) != 0U)
				output.flags |= KERN_SYSTEM_PROCESS_FILE_CLOEXEC;
			if (probe.object.type == FD_OBJECT_HANDLE) {
				output.kind = KERN_SYSTEM_FILE_KIND_HANDLE;
			} else if (probe.object.type == FD_OBJECT_FILE) {
				fill_file_entry(process,
						caller_cwdi,
						probe.object.data.file,
						&output);
			}

			(void)fd_object_put(&probe.object);
		} else if (next_slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
			output.map_start = probe.map_start;
			output.map_end = probe.map_end;
			output.map_prot = probe.map_prot;
			if (probe.mapped_file != NULL &&
			    probe.mapped_file->f_inode != NULL) {
				output.kind = inode_kind(
				    probe.mapped_file->f_inode);
				fill_inode_attributes(
				    probe.mapped_file->f_inode,
				    &output.device,
				    &output.rdev,
				    &output.inode,
				    &output.size,
				    &output.flags);
				fill_path_text(caller_cwdi,
					       &probe.mapped_file->f_path,
					       output.path,
					       sizeof(output.path),
					       &output.flags);
			}

			if (probe.mapped_file != NULL)
				(void)file_close(probe.mapped_file);
		}
	}

	/* Drops table references before re-verifying the target credential. */
	if (caller_cwdi != NULL)
		cwdinfo_release(caller_cwdi);
	if (probe.vmspace != NULL)
		vmspace_put(probe.vmspace);
	if (probe.files != NULL)
		filedesc_destroy(probe.files);
	if (probe.cwdi != NULL)
		cwdinfo_release(probe.cwdi);

	/* Rejects the read if a concurrent exec changed the target's euid. */
	if (!target_euid_matches(process, initial_euid)) {
		process_release(process);
		return EACCES;
	}

	process_release(process);

	/* Reports a walk boundary or error such as ENOENT or EINVAL. */
	if (walk_error != 0)
		return walk_error;

	/* Copies the completed record to the caller. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Returns the next record lock held through a process's descriptor table.
 *
 * POSIX locks are reported at the lowest descriptor pointing to an inode,
 * and OFD or flock locks are reported at the lowest descriptor pointing to
 * each open file description.
 */
int
system_get_process_lock(
	uintptr_t argument)
{
	struct system_process_lock input;
	struct system_process_lock output;
	struct process_lock_probe_context probe;
	struct process *process;
	struct cwdinfo *caller_cwdi;
	struct ucred *caller_credential;
	struct ucred *target_credential;
	uid_t initial_euid;
	int32_t next_descriptor;
	uint32_t next_ordinal;
	uint32_t ignored_flags;
	int error;
	int walk_error;

	/* Reads and validates the versioned query. */
	error = copyin(argument, &input, sizeof(input));
	if (error != 0)
		return error;
	if (input.version != KERN_SYSTEM_PROCESS_LOCK_VERSION ||
	    input.struct_size != sizeof(input))
		return EINVAL;

	/* Ensures a calling process context is present. */
	if (curthread == NULL || curthread->proc == NULL)
		return ESRCH;

	/* Looks up the target process before acquiring its descriptor table. */
	process = process_find_ref(input.pid);
	if (process == NULL)
		return ESRCH;

	/* Retains the target's descriptor table before checking credentials. */
	kern_memset(&probe, 0, sizeof(probe));
	probe.process = process;
	retain_target_tables(process, NULL, &probe.files, NULL);
	caller_cwdi = retain_process_cwdi(curthread->proc);

	/* Verifies that the caller may inspect this process. */
	caller_credential = cred_process_ref(curthread->proc);
	target_credential = cred_process_ref(process);
	if (caller_credential == NULL ||
	    target_credential == NULL ||
	    (caller_credential->euid != 0 &&
	     caller_credential->euid != target_credential->euid)) {
		if (target_credential != NULL)
			cred_release(target_credential);
		if (caller_credential != NULL)
			cred_release(caller_credential);
		if (caller_cwdi != NULL)
			cwdinfo_release(caller_cwdi);
		if (probe.files != NULL)
			filedesc_destroy(probe.files);
		process_release(process);
		return EACCES;
	}

	initial_euid = target_credential->euid;
	cred_release(target_credential);
	cred_release(caller_credential);

	/* Zero-initializes the entire response so no padding bytes leak. */
	kern_memset(&output, 0, sizeof(output));
	output.version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	output.struct_size = sizeof(output);
	output.pid = input.pid;

	/* Finds and retains the next lock after the caller's cursor. */
	next_descriptor = -1;
	next_ordinal = 0U;
	walk_error = system_process_lock_next_cursor(input.descriptor,
						   input.ordinal,
						   KERN_OPEN_MAX,
						   SYSTEM_PROCESS_LOCK_ORDINAL_MAX,
						   probe_process_lock,
						   &probe,
						   &next_descriptor,
						   &next_ordinal);
	if (walk_error == 0) {
		output.descriptor = next_descriptor;
		output.ordinal = next_ordinal;
		output.kind = probe.view.kind;
		output.type = probe.view.type;
		output.flags = probe.view.flags;
		output.start = probe.view.start;
		output.end = probe.view.end;
		if (probe.view.kind != KERN_SYSTEM_LOCK_POSIX)
			output.description = probe.file->f_serial;

		/* Fills inode metadata and path without triggering external I/O. */
		if (probe.file->f_inode != NULL) {
			ignored_flags = 0U;
			fill_inode_attributes(probe.file->f_inode,
					      &output.device,
					      NULL,
					      &output.inode,
					      &output.size,
					      &ignored_flags);
		}

		ignored_flags = 0U;
		fill_path_text(caller_cwdi,
			       &probe.file->f_path,
			       output.path,
			       sizeof(output.path),
			       &ignored_flags);
		(void)file_close(probe.file);
	}

	/* Drops table references before re-verifying the target credential. */
	if (caller_cwdi != NULL)
		cwdinfo_release(caller_cwdi);
	if (probe.files != NULL)
		filedesc_destroy(probe.files);

	/* Rejects the read if a concurrent exec changed the target's euid. */
	if (!target_euid_matches(process, initial_euid)) {
		process_release(process);
		return EACCES;
	}

	process_release(process);

	/* Reports a walk boundary or error such as ENOENT or EINVAL. */
	if (walk_error != 0)
		return walk_error;

	/* Copies the completed record to the caller. */
	error = copyout(&output, argument, sizeof(output));
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Probes one (slot, index) candidate and retains its backing object on match. */
static int
probe_process_file(
	void *context,
	uint32_t slot,
	int32_t index)
{
	struct process_file_probe_context *probe;
	struct vm_region *region;
	unsigned long irq;
	unsigned ordinal;
	unsigned capacity;
	int error;

	probe = context;

	/* Handles CWD and ROOT from the retained directory context. */
	if (slot == KERN_SYSTEM_PROCESS_FILE_CWD ||
	    slot == KERN_SYSTEM_PROCESS_FILE_ROOT) {
		if (probe->cwdi == NULL)
			return 0;

		/* Samples cwd or root under the cwdinfo spinlock. */
		irq = spin_lock_irqsave(&probe->cwdi->lock);

		if (slot == KERN_SYSTEM_PROCESS_FILE_CWD) {
			if (probe->cwdi->cwd.p_inode != NULL) {
				path_set(&probe->path,
					 probe->cwdi->cwd.p_mount,
					 probe->cwdi->cwd.p_inode);
			}
		} else {
			if (probe->cwdi->root.p_inode != NULL) {
				path_set(&probe->path,
					 probe->cwdi->root.p_mount,
					 probe->cwdi->root.p_inode);
			}
		}

		spin_unlock_irqrestore(&probe->cwdi->lock, irq);

		if (probe->path.p_inode != NULL)
			return 1;
		return 0;
	}

	/* Handles DESCRIPTOR from the retained descriptor table. */
	if (slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR) {
		if (probe->files == NULL)
			return -1;

		/* Checks table capacity so empty slots beyond capacity end the walk. */
		irq = spin_lock_irqsave(&probe->files->lock);

		capacity = probe->files->capacity;

		spin_unlock_irqrestore(&probe->files->lock, irq);

		if (index < 0 || (unsigned)index >= capacity)
			return -1;
		error = filedesc_get_object_ref(probe->files,
						index,
						&probe->object);
		if (error != 0)
			return 0;
		error = filedesc_get_flags(probe->files,
					   index,
					   &probe->fd_flags);
		if (error != 0) {
			(void)fd_object_put(&probe->object);
			return 0;
		}

		return 1;
	}

	/* Handles MAPPED by walking file-backed regions in start-address order. */
	if (slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
		if (probe->vmspace == NULL || index < 0)
			return -1;

		/* Walks regions under a shared read lock on the address space. */
		rwlock_rlock(&probe->vmspace->lock);

		ordinal = 0U;
		for (region = probe->vmspace->regions;
		     region != NULL;
		     region = region->next) {
			if (region->backing != VM_BACKING_FILE ||
			    region->file == NULL)
				continue;
			if (ordinal == (unsigned)index) {
				probe->mapped_file = region->file;
				file_ref(probe->mapped_file);
				probe->map_start = (uint64_t)region->start;
				probe->map_end = (uint64_t)(region->start +
							    region->size);
				probe->map_prot = region->prot;
				rwlock_runlock(&probe->vmspace->lock);
				return 1;
			}
			ordinal++;
		}

		rwlock_runlock(&probe->vmspace->lock);
		return -1;
	}

	/* Unknown slot. */
	return -1;
}

/* Probes one (descriptor, ordinal) lock entry with deduplication rules. */
static int
probe_process_lock(
	void *context,
	int32_t descriptor,
	uint32_t ordinal)
{
	struct process_lock_probe_context *probe;
	struct file *file;
	struct inode *inode;
	struct process *posix_owner;
	struct file *file_owner;
	unsigned long irq;
	int32_t earlier;
	int seen_file;
	int seen_inode;
	int error;

	probe = context;
	if (probe->files == NULL || descriptor < 0)
		return -1;

	/* Inspects the slot and checks earlier slots for duplicate inode/file. */
	file = NULL;
	inode = NULL;
	seen_file = 0;
	seen_inode = 0;
	irq = spin_lock_irqsave(&probe->files->lock);

	if ((unsigned)descriptor >= probe->files->capacity) {
		spin_unlock_irqrestore(&probe->files->lock, irq);
		return -1;
	}

	if (probe->files->entries[descriptor].state == FILEDESC_SLOT_LIVE &&
	    probe->files->entries[descriptor].object.type == FD_OBJECT_FILE) {
		file = probe->files->entries[descriptor].object.data.file;
		inode = file->f_inode;
		if (inode != NULL) {
			for (earlier = 0; earlier < descriptor; earlier++) {
				if (probe->files->entries[earlier].state !=
				    FILEDESC_SLOT_LIVE ||
				    probe->files->entries[earlier].object.type !=
				    FD_OBJECT_FILE)
					continue;
				if (probe->files->entries[earlier].object.data.file ==
				    file) {
					seen_file = 1;
					seen_inode = 1;
					break;
				}
				if (probe->files->entries[earlier].object.data.file->f_inode ==
				    inode)
					seen_inode = 1;
			}
			if (!seen_file || !seen_inode)
				file_ref(file);
			else
				file = NULL;
		} else {
			file = NULL;
		}
	}

	spin_unlock_irqrestore(&probe->files->lock, irq);

	if (file == NULL)
		return 0;

	/* Queries the inode's lock list outside the descriptor table lock. */
	posix_owner = seen_inode ? NULL : probe->process;
	file_owner = seen_file ? NULL : file;
	error = record_lock_report(inode,
				   posix_owner,
				   file_owner,
				   ordinal,
				   &probe->view);
	if (error != 0) {
		(void)file_close(file);
		return 0;
	}

	probe->file = file;

	/* Reports a matching lock. */
	return 1;
}

/* Retains a process's current working and root directory state. */
static struct cwdinfo *
retain_process_cwdi(
	struct process *process)
{
	struct cwdinfo *cwdi;
	unsigned long irq;

	cwdi = NULL;
	if (process == NULL)
		return NULL;

	/* Copies and retains cwdi under the process lock. */
	irq = spin_lock_irqsave(&process->lock);

	if (process->cwdi != NULL) {
		cwdi = process->cwdi;
		cwdinfo_retain(cwdi);
	}

	spin_unlock_irqrestore(&process->lock, irq);

	/* Reports the retained cwdinfo, or NULL. */
	return cwdi;
}

/* Retains the requested process tables under one hold of the process lock. */
static void
retain_target_tables(
	struct process *process,
	struct cwdinfo **cwdi,
	struct filedesc **files,
	struct vmspace **vmspace)
{
	unsigned long irq;

	/* Takes strong references to live tables before dropping the lock. */
	irq = spin_lock_irqsave(&process->lock);

	if (cwdi != NULL && process->cwdi != NULL) {
		*cwdi = process->cwdi;
		cwdinfo_retain(*cwdi);
	}

	if (files != NULL && process->fd != NULL) {
		*files = process->fd;
		filedesc_ref(*files);
	}

	if (vmspace != NULL && process->vmspace != NULL) {
		*vmspace = process->vmspace;
		vmspace_ref(*vmspace);
	}

	spin_unlock_irqrestore(&process->lock, irq);
}

/* Re-checks that the target process still carries the initial effective uid. */
static int
target_euid_matches(
	struct process *process,
	uid_t expected)
{
	struct ucred *credential;
	int matches;

	/* Samples the current credential and compares its effective uid. */
	credential = cred_process_ref(process);
	matches = 0;
	if (credential != NULL) {
		if (credential->euid == expected)
			matches = 1;
		cred_release(credential);
	}

	/* Reports whether the euid stayed unchanged. */
	return matches;
}

/* Maps an internal inode type to the UAPI file kind number. */
static unsigned
inode_kind(
	const struct inode *inode)
{
	if (inode == NULL)
		return KERN_SYSTEM_FILE_KIND_UNKNOWN;

	/* Translates each VFS inode type to its public kind constant. */
	switch (inode->i_type) {
	case INODE_REG:
		return KERN_SYSTEM_FILE_KIND_REGULAR;
	case INODE_DIR:
		return KERN_SYSTEM_FILE_KIND_DIRECTORY;
	case INODE_CHAR:
		return KERN_SYSTEM_FILE_KIND_CHARACTER;
	case INODE_BLOCK:
		return KERN_SYSTEM_FILE_KIND_BLOCK;
	case INODE_FIFO:
		return KERN_SYSTEM_FILE_KIND_FIFO;
	case INODE_SYMLINK:
		return KERN_SYSTEM_FILE_KIND_SYMLINK;
	case INODE_SOCKET:
		return KERN_SYSTEM_FILE_KIND_SOCKET;
	default:
		return KERN_SYSTEM_FILE_KIND_UNKNOWN;
	}
}

/* Tests whether a mount delegates requests to an external daemon or network. */
static int
mount_is_external(
	const struct mount *mountp)
{
	if (mountp == NULL || mountp->m_type == NULL)
		return 0;
	if ((mountp->m_type->fs_flags & FILESYSTEM_EXTERNAL) != 0U)
		return 1;
	return 0;
}

/* Fills device, rdev, inode, size, and DELETED without calling external fs. */
static void
fill_inode_attributes(
	struct inode *inode,
	uint64_t *device,
	uint64_t *rdev,
	uint64_t *number,
	uint64_t *size,
	uint32_t *flags)
{
	struct stat status;
	int error;

	if (inode == NULL)
		return;

	/*
	 * External filesystems may block waiting on a daemon or network in
	 * i_op->getattr, so read only cached fields on those mounts.
	 */
	if (mount_is_external(inode->i_mount)) {
		*device = (uint64_t)mount_device_number(inode->i_mount);
		if (rdev != NULL)
			*rdev = (uint64_t)inode->i_rdev;
		*number = (uint64_t)inode->i_ino;
		if (inode->i_size > 0)
			*size = (uint64_t)inode->i_size;
		if (inode->i_linkcount == 0 ||
		    (inode->i_flags & INODE_DEAD) != 0U)
			*flags |= KERN_SYSTEM_PROCESS_FILE_DELETED;
		return;
	}

	/* Local filesystems compute stat attributes solely from kernel memory. */
	kern_memset(&status, 0, sizeof(status));
	error = inode_getattr(inode, &status);
	if (error == 0) {
		*device = (uint64_t)status.st_dev;
		if (rdev != NULL)
			*rdev = (uint64_t)status.st_rdev;
		*number = (uint64_t)status.st_ino;
		if (status.st_size > 0)
			*size = (uint64_t)status.st_size;
		if (status.st_nlink == 0 ||
		    inode->i_linkcount == 0 ||
		    (inode->i_flags & INODE_DEAD) != 0U)
			*flags |= KERN_SYSTEM_PROCESS_FILE_DELETED;
	} else if (inode->i_linkcount == 0 ||
		   (inode->i_flags & INODE_DEAD) != 0U) {
		*flags |= KERN_SYSTEM_PROCESS_FILE_DELETED;
	}
}

/* Resolves a path relative to the caller's root and tail-truncates if needed. */
static void
fill_path_text(
	struct cwdinfo *caller_cwdi,
	const struct path *target,
	char *destination,
	size_t capacity,
	uint32_t *flags)
{
	char *buffer;
	int error;

	if (caller_cwdi == NULL ||
	    target == NULL ||
	    target->p_mount == NULL ||
	    target->p_inode == NULL)
		return;

	/* Uses a scratch buffer instead of placing PATH_MAX on the kernel stack. */
	buffer = kern_path_buffer_get();
	if (buffer == NULL)
		return;

	error = fs_path_of(caller_cwdi, target, buffer, KERN_PATH_BUFFER_BYTES);
	if (error == 0) {
		*flags |= system_process_file_copy_path(destination,
							capacity,
							buffer);
	}

	kern_path_buffer_put(buffer);
}

/* Reads a file's offset without blocking on another thread's I/O lock. */
static int64_t
read_file_offset(
	struct file *file)
{
	int64_t offset;

	if (file == NULL || file->f_inode == NULL)
		return -1;

	/* Only regular files, directories, and block devices track a file offset. */
	if (file->f_inode->i_type != INODE_REG &&
	    file->f_inode->i_type != INODE_DIR &&
	    file->f_inode->i_type != INODE_BLOCK)
		return -1;

#if UINTPTR_MAX > 0xffffffffU
	offset = (int64_t)atomic_u64_load_acquire(
	    (const volatile uint64_t *)&file->f_offset);
#else
	if (mutex_trylock(&file->f_lock)) {
		offset = (int64_t)file->f_offset;
		mutex_unlock(&file->f_lock);
	} else {
		offset = -1;
	}
#endif

	/* Reports the sampled offset or -1 if unavailable without blocking. */
	return offset;
}

/* Maps internal lock summary bits to UAPI process-file flags. */
static unsigned
translate_lock_summary(
	unsigned summary)
{
	unsigned flags;

	flags = 0U;
	if ((summary & RECORD_LOCK_SUMMARY_READ) != 0U)
		flags |= KERN_SYSTEM_PROCESS_FILE_LOCK_READ;
	if ((summary & RECORD_LOCK_SUMMARY_WRITE) != 0U)
		flags |= KERN_SYSTEM_PROCESS_FILE_LOCK_WRITE;
	if ((summary & RECORD_LOCK_SUMMARY_WHOLE) != 0U)
		flags |= KERN_SYSTEM_PROCESS_FILE_LOCK_WHOLE;

	/* Reports the mapped flags. */
	return flags;
}

/* Encodes a 32-bit host-order IPv4 address in network byte order. */
static void
store_be32(
	uint8_t out[4],
	uint32_t value)
{
	out[0] = (uint8_t)((value >> 24) & 0xffU);
	out[1] = (uint8_t)((value >> 16) & 0xffU);
	out[2] = (uint8_t)((value >> 8) & 0xffU);
	out[3] = (uint8_t)(value & 0xffU);
}

/* Encodes an IPv4-mapped IPv6 address (::ffff:a.b.c.d) in network order. */
static void
store_mapped_ipv4(
	uint8_t out[16],
	uint32_t value)
{
	kern_memset(out, 0, 10U);
	out[10] = 0xffU;
	out[11] = 0xffU;
	store_be32(out + 12, value);
}

/* Copies socket family, type, protocol, state, ports, and endpoints under lock. */
static void
fill_socket_info(
	struct socket *socket,
	struct system_process_file *output)
{
	const struct inet_socket *inet;
	const struct tcp_socket *tcp;
	struct sockaddr_un unix_address;
	socklen_t address_length;
	unsigned long irq;
	int connected;
	int error;

	if (socket == NULL)
		return;

	/* Takes the socket lock, matching net.tcpstats's locking order. */
	irq = spin_lock_irqsave(&socket->lock);

	output->socket_family = (uint32_t)socket->family;
	output->socket_type = (uint32_t)socket->type;
	output->socket_protocol = (uint32_t)socket->protocol;

	if (socket->family == AF_INET || socket->family == AF_INET6) {
		inet = (const struct inet_socket *)socket;
		if (socket->type == SOCK_STREAM &&
		    (socket->protocol == 0 ||
		     socket->protocol == IPPROTO_TCP)) {
			tcp = (const struct tcp_socket *)socket;
			output->socket_state = (uint32_t)tcp->state;
		}

		connected = (inet->inet_flags & INET_SOCKET_CONNECTED) != 0U;
		output->local_port = inet->local_port;
		if (connected)
			output->remote_port = inet->remote_port;

		if (inet->family == AF_INET6) {
			if (inet->mapped != 0U) {
				store_mapped_ipv4(output->local_address,
						  inet->local_address);
				if (connected)
					store_mapped_ipv4(output->remote_address,
							  inet->remote_address);
			} else {
				kern_memcpy(output->local_address,
					    inet->local6.s6_addr,
					    16U);
				if (connected)
					kern_memcpy(output->remote_address,
						    inet->remote6.s6_addr,
						    16U);
			}
		} else {
			store_be32(output->local_address, inet->local_address);
			if (connected)
				store_be32(output->remote_address,
					   inet->remote_address);
		}
	} else if (socket->family == AF_UNIX &&
		   socket->ops != NULL &&
		   socket->ops->getsockname != NULL) {
		address_length = (socklen_t)sizeof(unix_address);
		kern_memset(&unix_address, 0, sizeof(unix_address));
		error = socket->ops->getsockname(socket,
						 (struct sockaddr *)&unix_address,
						 &address_length);
		if (error == 0 &&
		    unix_address.sun_family == AF_UNIX &&
		    unix_address.sun_path[0] != '\0') {
			unix_address.sun_path[sizeof(unix_address.sun_path) - 1U] = '\0';
			output->flags |= system_process_file_copy_path(
			    output->path,
			    sizeof(output->path),
			    unix_address.sun_path);
		}
	}

	spin_unlock_irqrestore(&socket->lock, irq);
}

/* Fills a descriptor response record from an open file description. */
static void
fill_file_entry(
	struct process *target_process,
	struct cwdinfo *caller_cwdi,
	struct file *file,
	struct system_process_file *output)
{
	struct socket *socket;
	unsigned summary;

	if (file == NULL)
		return;

	output->description = file->f_serial;
	output->open_flags = (uint32_t)file_status_flags_get(file);

	/* Files backed by an inode report inode attributes, offset, locks, and path. */
	if (file->f_inode != NULL) {
		output->kind = inode_kind(file->f_inode);
		fill_inode_attributes(file->f_inode,
				      &output->device,
				      &output->rdev,
				      &output->inode,
				      &output->size,
				      &output->flags);
		output->offset = read_file_offset(file);
		summary = record_lock_summary(file->f_inode,
					      target_process,
					      file);
		output->flags |= translate_lock_summary(summary);
		fill_path_text(caller_cwdi,
			       &file->f_path,
			       output->path,
			       sizeof(output->path),
			       &output->flags);
		socket = socket_from_file(file);
		if (socket != NULL)
			fill_socket_info(socket, output);
		return;
	}

	/* Anonymous pipes and sockets use f_serial as their inode number, matching fstat. */
	output->inode = (uint64_t)(ino_t)file->f_serial;
	if (pipe_file_is_pipe(file)) {
		output->kind = KERN_SYSTEM_FILE_KIND_PIPE;
		return;
	}

	socket = socket_from_file(file);
	if (socket != NULL) {
		output->kind = KERN_SYSTEM_FILE_KIND_SOCKET;
		fill_socket_info(socket, output);
	}
}
