/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * POSIX message queues in the kernel.
 *
 * A queue is an object with a name, an owner and a mode, and a fixed set of
 * message slots (frames) taken when it is created.  A descriptor returned by
 * the open call is a pseudo file whose private data is the queue; the queue
 * lives while the name table or any open file refers to it.  Every table
 * and every queue is guarded by sysv_ipc_lock and waited on through
 * sysv_ipc_waitq, which the System V part shares: a change wakes every
 * waiter and each tests its own condition again.
 *
 * Counts.  A queue holds maxmsg frames, each in exactly one of two arrays:
 * queue (messages, highest priority first) or free (unused).  A send takes
 * a frame from free at once, copies the text in without the lock, and then
 * puts the frame in queue; a receive takes a frame out of queue, copies the
 * text out without the lock, and then puts the frame back in free.  So
 * curmsgs is maxmsg minus the free frames, a frame in the middle of a send
 * or a receive still counts as a message, and the queue is full exactly
 * when no frame is free.  A receive looks only at the frames in queue, so a
 * queue whose only message is still being copied in looks empty to it until
 * that send finishes; the send wakes the waiters when it does.
 *
 * Notification.  One process at a time may register to be told when a
 * message arrives at an empty queue that no receiver is waiting on.  The
 * registration names the process, the file it was made through, and what to
 * send.  The send takes the registration out under the lock and delivers
 * the signal after the lock is released, since signal delivery takes locks
 * that rank before the table lock.  A registration is removed when the file
 * it was made through is closed by its last holder, when the registering
 * process closes any descriptor of that file (a duplicated descriptor
 * included), and when the process ends.  A descriptor another process holds
 * through fork does not remove it.
 *
 * Time.  A timed call converts the absolute real-time deadline to a
 * scheduler deadline once, on entry.  A restart after a signal handler
 * converts it again, so the wait does not grow; a change of the real-time
 * clock while asleep is not followed.
 */

#include <kern/posix-mq.h>

#include <kern/clock.h>
#include <kern/cred.h>
#include <kern/file.h>
#include <kern/filedesc.h>
#include <kern/ipc-logic.h>
#include <kern/kmem.h>
#include <kern/process.h>
#include <kern/signal.h>
#include <kern/sysv-ipc.h>
#include <kern/thread.h>
#include <kern/uaccess.h>
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/posix-mq.h>
#include <uapi/signal.h>
#include <uapi/system.h>
#include <uapi/time.h>

#include <stddef.h>
#include <stdint.h>

/*
 * One message slot: its length and priority, then the text.
 *
 * A frame belongs to one queue for as long as the queue lives; it is in
 * the queue's message array or its free array, or in the hands of one send
 * or receive between the two.
 */
struct posix_mq_frame {
	size_t length;
	uint32_t priority;
	unsigned char text[];
};

/*
 * A queue; it lives while the name table or an open file refers to it.
 *
 * Every field is guarded by sysv_ipc_lock.  refs counts the name (until
 * unlink) and each open file; the queue is released with the last one.
 */
struct posix_mq {
	char name[KERN_POSIX_MQ_NAME_MAX + 2U];	/* "/", the longest name, NUL */
	uint32_t uid, gid, mode;
	int64_t maxmsg, msgsize;
	uint64_t reserve;
	unsigned refs, unlinked;
	struct posix_mq_frame **queue;	/* queued, highest priority first */
	uint32_t *priorities;		/* the priority of each queued frame */
	uint32_t count;			/* frames in queue */
	struct posix_mq_frame **free;	/* unused frames */
	uint32_t free_count;
	uint32_t receivers_waiting;
	struct process *notify_process;	/* a reference, NULL for none */
	struct file *notify_file;
	uint32_t notify_kind;
	int32_t notify_signo;
	uint64_t notify_value;
	struct posix_mq *list_next;	/* the next queue of mq_list */
};

/*
 * A registration taken out of a queue, ready to be delivered.
 *
 * The process is the reference the registration held; delivery releases
 * it.  A notice with a NULL process holds nothing.
 */
struct posix_mq_notice {
	struct process *process;
	uint32_t kind;
	int32_t signo;
	uint64_t value;
};

/*
 * When a call may stop waiting.
 *
 * deadline is in scheduler ticks, 0 for none.  wait_error is what a call
 * that would have to wait reports instead (a bad time given, or a time
 * already past), 0 when it may wait.  flags are the WAITQ_ flags of its
 * sleeps.
 */
struct posix_mq_timing {
	uint64_t deadline;
	int wait_error;
	unsigned flags;
};

_Static_assert(sizeof(struct posix_mq_frame) <= IPC_LOGIC_MQ_FRAME_HEADER, "mq frame header");

/*
 * The names of the queues that exist, by slot.
 *
 * Guarded by sysv_ipc_lock.  A NULL slot is free.  A queue is here from
 * its creation until it is unlinked.
 */
static struct posix_mq *mq_table[KERN_POSIX_MQ_SLOTS];

/*
 * Every queue that has a name or an open file, newest first.
 *
 * Guarded by sysv_ipc_lock.  It reaches the queues the name table no
 * longer holds, so a process's notification can be removed from one that
 * was unlinked while still open.
 */
static struct posix_mq *mq_list;

/*
 * The bytes all queues hold against the system-wide limit.
 *
 * Guarded by sysv_ipc_lock.  It is the sum of reserve over mq_list.
 */
static uint64_t mq_reserved;

static ssize_t mq_file_read(struct file *file, void *buffer, size_t length);
static ssize_t mq_file_write(struct file *file, const void *buffer, size_t length);
static int mq_file_close(struct file *file);
static void mq_file_descriptor_closed(struct file *file, struct process *owner);
static struct posix_mq *mq_alloc(const char *name, int64_t maxmsg, int64_t msgsize, uint64_t reserve);
static void mq_free(struct posix_mq *queue);
static struct posix_mq *mq_find_locked(const char *name);
static struct posix_mq *mq_unref_locked(struct posix_mq *queue);
static void mq_notice_take_locked(struct posix_mq *queue, struct posix_mq_notice *notice);
static void mq_notice_send(struct posix_mq_notice *notice);
static int mq_allows(const struct posix_mq *queue, unsigned want);
static int mq_user_address(uint64_t value, uintptr_t *address);
static int mq_timing(const struct kern_posix_mq_xfer *xfer, struct posix_mq_timing *timing);
static int mq_file_get(int descriptor, struct file **file);
static int mq_transfer_begin(const uintptr_t args[6], unsigned writing, struct file **file, struct kern_posix_mq_xfer *xfer, struct posix_mq_timing *timing);
static int mq_wait_locked(struct posix_mq *queue, unsigned receiving, const struct posix_mq_timing *timing);
static intptr_t mq_open(const uintptr_t args[6]);
static intptr_t mq_open_once(struct process *process, const char *name, unsigned oflag, const uintptr_t args[6]);
static int mq_exists(const char *name);
static int mq_open_locked(const char *name, unsigned oflag, mode_t mode, struct posix_mq **fresh, struct file *file);
static intptr_t mq_unlink(const uintptr_t args[6]);
static int mq_unlink_locked(const char *name, struct posix_mq **dead);
static intptr_t mq_send(const uintptr_t args[6]);
static int mq_send_file(struct file *file, const struct kern_posix_mq_xfer *xfer, const struct posix_mq_timing *timing);
static intptr_t mq_receive(const uintptr_t args[6]);
static intptr_t mq_receive_file(struct file *file, uintptr_t xfer_address, const struct kern_posix_mq_xfer *xfer, const struct posix_mq_timing *timing);
static intptr_t mq_getattr(const uintptr_t args[6]);
static intptr_t mq_setattr(const uintptr_t args[6]);
static void mq_fill_attr(struct file *file, struct kern_posix_mq_attr *attr);
static intptr_t mq_notify(const uintptr_t args[6]);
static int mq_notify_register(struct file *file, const struct kern_posix_mq_notify *notify);

/*
 * The operations of a message-queue descriptor.
 *
 * A queue is not a stream: reading and writing it as a file is refused, and
 * every operation that has no table entry reports its own error.  The
 * close entry runs with the last reference to the file, the closed entry
 * each time a descriptor of the file is closed, and exec closes the
 * descriptors whether or not they are marked close-on-exec.
 */
static const struct file_ops posix_mq_file_ops = {
	.read = mq_file_read,
	.write = mq_file_write,
	.close = mq_file_close,
	.descriptor_closed = mq_file_descriptor_closed,
	.close_on_exec = 1U,
};

/*
 * Removes the message-queue notifications a process registered.
 *
 * No lock is held by the caller.  A queue holds one reference to the
 * process it will notify, which this releases, one queue at a time since
 * a reference is released outside the lock.
 */
void
posix_mq_process_exit(
	struct process *process)
{
	struct posix_mq *queue;
	struct process *held;

	/* Removes registrations until the process has none left. */
	for (;;) {
		held = NULL;

		/* Finds a registration of the process and takes it away. */
		mutex_lock(&sysv_ipc_lock);

		for (queue = mq_list; queue != NULL; queue = queue->list_next) {
			if (queue->notify_process != process)
				continue;

			/* Takes the reference the registration held. */
			held = queue->notify_process;
			queue->notify_process = NULL;
			queue->notify_file = NULL;
			break;
		}

		mutex_unlock(&sysv_ipc_lock);

		/* No registration is left. */
		if (held == NULL)
			break;

		/* Releases the reference outside the lock. */
		process_release(held);
	}
}

/*
 * Describes the named queue in a slot of the name table.
 *
 * A queue that was unlinked has left the table and is not described.
 */
int
posix_mq_describe(
	uint32_t index,
	struct system_mqueue_info *info)
{
	struct posix_mq *queue;
	uint32_t message;
	uint64_t used;
	size_t length;

	/* Past the last slot there is nothing more to list. */
	if (index >= KERN_POSIX_MQ_SLOTS)
		return ENOENT;

	/* Clears the answer so no byte of the kernel's memory is left in it. */
	kern_memset(info, 0, sizeof(*info));
	info->index = index;
	info->version = KERN_SYSTEM_MQUEUE_VERSION;
	info->struct_size = sizeof(*info);

	/* Reads the slot under the lock that guards the table and the queues. */
	mutex_lock(&sysv_ipc_lock);

	queue = mq_table[index];
	if (queue == NULL) {
		mutex_unlock(&sysv_ipc_lock);
		return ENXIO;
	}

	/* Copies the queue's identity and shape. */
	info->uid = queue->uid;
	info->gid = queue->gid;
	info->mode = queue->mode;
	info->messages = queue->count;
	info->maximum_messages = queue->maxmsg;
	info->message_size = queue->msgsize;

	/* Adds up the lengths of the queued messages; there are at most 1024. */
	used = 0U;
	for (message = 0U; message < queue->count; message++)
		used += queue->queue[message]->length;
	info->used_bytes = used;

	/* Copies the name, cut to leave the closing NUL the answer was cleared with. */
	length = kern_strlen(queue->name);
	if (length >= sizeof(info->name))
		length = sizeof(info->name) - 1U;
	kern_memcpy(info->name, queue->name, length);

	mutex_unlock(&sysv_ipc_lock);

	/* Succeeded: the queue is described. */
	return 0;
}

/*
 * Runs the message-queue system call.
 *
 * The first argument selects the operation.  A failure is returned as a
 * negative error number.
 */
intptr_t
sys_posix_mq_call(
	const uintptr_t args[6])
{
	intptr_t result;

	/* Dispatches on the operation. */
	switch ((uint32_t)args[0]) {
	case KERN_POSIX_MQ_OPEN:
		result = mq_open(args);
		break;
	case KERN_POSIX_MQ_UNLINK:
		result = mq_unlink(args);
		break;
	case KERN_POSIX_MQ_SEND:
		result = mq_send(args);
		break;
	case KERN_POSIX_MQ_RECEIVE:
		result = mq_receive(args);
		break;
	case KERN_POSIX_MQ_GETATTR:
		result = mq_getattr(args);
		break;
	case KERN_POSIX_MQ_SETATTR:
		result = mq_setattr(args);
		break;
	case KERN_POSIX_MQ_NOTIFY:
		result = mq_notify(args);
		break;
	default:
		result = -EINVAL;
		break;
	}

	/* Reports the operation's result. */
	return result;
}

/* Refuses to read a queue as a file. */
static ssize_t
mq_file_read(
	struct file *file,
	void *buffer,
	size_t length)
{
	(void)file;
	(void)buffer;
	(void)length;

	/* A queue is read with the receive call only. */
	return -EBADF;
}

/* Refuses to write a queue as a file. */
static ssize_t
mq_file_write(
	struct file *file,
	const void *buffer,
	size_t length)
{
	(void)file;
	(void)buffer;
	(void)length;

	/* A queue is written with the send call only. */
	return -EBADF;
}

/*
 * Closes the last reference to a queue's file.
 *
 * The registration made through this file goes with it, and the file's
 * hold on the queue ends; the queue is released with its last hold.
 */
static int
mq_file_close(
	struct file *file)
{
	struct posix_mq *queue;
	struct posix_mq *dead;
	struct process *held;

	/* A file that never reached a queue has nothing to give back. */
	queue = file->f_data;
	if (queue == NULL)
		return 0;

	/* Removes this file's registration and gives up its hold. */
	held = NULL;
	mutex_lock(&sysv_ipc_lock);

	if (queue->notify_file == file) {
		held = queue->notify_process;
		queue->notify_process = NULL;
		queue->notify_file = NULL;
	}

	/* Gives up the file's hold; the last hold frees the queue. */
	dead = mq_unref_locked(queue);

	mutex_unlock(&sysv_ipc_lock);

	/* Releases the registered process outside the lock. */
	if (held != NULL) {
		process_release(held);
	}

	/* Releases a queue nobody holds any more, outside the lock. */
	if (dead != NULL) {
		mq_free(dead);
	}

	/* The file no longer names the queue. */
	file->f_data = NULL;

	/* Succeeded: the file no longer refers to the queue. */
	return 0;
}

/*
 * Removes the registration of a process that closed a descriptor of the file.
 *
 * The registration is the owner's own; a descriptor another process holds
 * (a forked child's, for one) leaves it alone.  A duplicated descriptor of
 * the owner's removes it too, since the registration is per file.
 */
static void
mq_file_descriptor_closed(
	struct file *file,
	struct process *owner)
{
	struct posix_mq *queue;
	struct process *held;

	/* A file that never reached a queue has no registration. */
	queue = file->f_data;
	if (queue == NULL)
		return;

	/* Removes the registration when the owner made it through this file. */
	held = NULL;
	mutex_lock(&sysv_ipc_lock);

	if (queue->notify_process != NULL &&
	    queue->notify_process == owner &&
	    queue->notify_file == file) {
		held = queue->notify_process;
		queue->notify_process = NULL;
		queue->notify_file = NULL;
	}

	mutex_unlock(&sysv_ipc_lock);

	/* Releases the registered process outside the lock. */
	if (held != NULL)
		process_release(held);
}

/*
 * Allocates a queue with all its frames.
 *
 * The queue starts with every frame free, one reference (the caller's),
 * and no owner; it is not linked anywhere.  Reports NULL when memory runs
 * out, with nothing left allocated.
 */
static struct posix_mq *
mq_alloc(
	const char *name,
	int64_t maxmsg,
	int64_t msgsize,
	uint64_t reserve)
{
	struct posix_mq *queue;
	struct posix_mq_frame *frame;
	int64_t index;
	size_t length;

	/* Allocates the queue's header. */
	queue = kern_calloc(1U, sizeof(*queue));
	if (queue == NULL)
		return NULL;

	/* Records the identity and the shape. */
	length = kern_strlen(name);
	kern_memcpy(queue->name, name, length + 1U);
	queue->maxmsg = maxmsg;
	queue->msgsize = msgsize;
	queue->reserve = reserve;
	queue->refs = 1U;

	/* Allocates the array of queued frames. */
	queue->queue = kern_calloc((size_t)maxmsg, sizeof(queue->queue[0]));
	if (queue->queue == NULL) {
		mq_free(queue);
		return NULL;
	}

	/* Allocates the array that holds the priority of each queued frame. */
	queue->priorities = kern_calloc((size_t)maxmsg, sizeof(queue->priorities[0]));
	if (queue->priorities == NULL) {
		mq_free(queue);
		return NULL;
	}

	/* Allocates the array of free frames. */
	queue->free = kern_calloc((size_t)maxmsg, sizeof(queue->free[0]));
	if (queue->free == NULL) {
		mq_free(queue);
		return NULL;
	}

	/* Allocates every frame, each sized for the longest message. */
	for (index = 0; index < maxmsg; index++) {
		frame = kern_malloc(sizeof(*frame) + (size_t)msgsize);
		if (frame == NULL) {
			mq_free(queue);
			return NULL;
		}

		/* Puts the frame among the free ones. */
		queue->free[queue->free_count] = frame;
		queue->free_count++;
	}

	/* Succeeded: the queue is ready to be linked. */
	return queue;
}

/*
 * Releases a queue, its frames and its arrays; a NULL queue is ignored.
 *
 * Nobody refers to the queue and it is linked nowhere.  Frames sit in one
 * of the two arrays, since no send or receive is in progress when the last
 * reference is gone.
 */
static void
mq_free(
	struct posix_mq *queue)
{
	uint32_t index;

	/* A missing queue needs nothing. */
	if (queue == NULL)
		return;

	/* Releases the frames that hold messages. */
	for (index = 0U; index < queue->count; index++)
		kern_free(queue->queue[index]);

	/* Releases the frames that are free. */
	for (index = 0U; index < queue->free_count; index++)
		kern_free(queue->free[index]);

	/* Releases the arrays and the header. */
	kern_free(queue->queue);
	kern_free(queue->priorities);
	kern_free(queue->free);
	kern_free(queue);
}

/*
 * Finds the queue a name is bound to.
 *
 * Caller holds the lock.  Reports NULL when no queue has the name.
 */
static struct posix_mq *
mq_find_locked(
	const char *name)
{
	uint32_t slot;
	int different;

	/* Looks at each bound name. */
	for (slot = 0U; slot < KERN_POSIX_MQ_SLOTS; slot++) {
		if (mq_table[slot] == NULL)
			continue;

		/* Compares the names. */
		different = kern_strcmp(mq_table[slot]->name, name);
		if (different == 0)
			return mq_table[slot];
	}

	/* Reports that the name is unbound. */
	return NULL;
}

/*
 * Gives up one reference to a queue.
 *
 * Caller holds the lock.  With the last reference the queue leaves the list
 * and its bytes return to the system-wide count; it is reported so the
 * caller frees it after releasing the lock.  Otherwise reports NULL.
 */
static struct posix_mq *
mq_unref_locked(
	struct posix_mq *queue)
{
	struct posix_mq **link;

	/* Gives up the reference. */
	queue->refs--;
	if (queue->refs != 0U)
		return NULL;

	/* Finds the link that points at the queue on the list of live queues. */
	link = &mq_list;
	while (*link != NULL && *link != queue)
		link = &(*link)->list_next;

	/* Takes the queue off the list. */
	if (*link == queue)
		*link = queue->list_next;

	/* Returns the bytes the queue held. */
	mq_reserved -= queue->reserve;

	/* Reports the queue for release outside the lock. */
	return queue;
}

/*
 * Takes the registration out of a queue into a notice.
 *
 * Caller holds the lock.  The reference to the process moves to the notice.
 */
static void
mq_notice_take_locked(
	struct posix_mq *queue,
	struct posix_mq_notice *notice)
{
	/* Copies what delivery needs. */
	notice->process = queue->notify_process;
	notice->kind = queue->notify_kind;
	notice->signo = queue->notify_signo;
	notice->value = queue->notify_value;

	/* The queue has no registration now. */
	queue->notify_process = NULL;
	queue->notify_file = NULL;
}

/*
 * Delivers a notice and releases its reference to the process.
 *
 * No lock is held: signal delivery takes the process lock, which ranks
 * before the table lock.  A signal that cannot be queued because the
 * process's queue is full is dropped; the registration is gone either way,
 * as it is after any notification.
 */
static void
mq_notice_send(
	struct posix_mq_notice *notice)
{
	struct signal_info info;
	const struct ucred *cred;
	int signo;

	/* A notice that holds nothing needs nothing. */
	if (notice->process == NULL)
		return;

	/* A registration of kind none only occupies the slot; nothing is sent. */
	if (notice->kind == KERN_POSIX_MQ_NOTIFY_NONE) {
		process_release(notice->process);
		notice->process = NULL;
		return;
	}

	/* A thread notification travels as the signal the C library listens on. */
	signo = notice->signo;
	if (notice->kind == KERN_POSIX_MQ_NOTIFY_THREAD)
		signo = __KERN_SIGEV_THREAD_SIGNAL;

	/* Describes the signal as sent by the message queue, from the sender. */
	kern_memset(&info, 0, sizeof(info));
	info.code = SI_MESGQ;
	info.value = notice->value;
	if (curthread != NULL && curthread->proc != NULL)
		info.pid = curthread->proc->pid;

	/* The sender's real user ID is what the receiver is told. */
	cred = cred_current();
	if (cred != NULL)
		info.uid = cred->ruid;

	/* Queues the signal to the registered process; a full queue drops it. */
	(void)signal_send_process_info(notice->process, signo, &info);

	/* Releases the reference the registration held. */
	process_release(notice->process);
	notice->process = NULL;
}

/*
 * Tells whether the caller may open or use a queue with the wanted access.
 *
 * The queue's owner, its group (the effective group and the supplementary
 * groups, as for a file) and everyone else are judged by the mode's three
 * classes, and the superuser always passes.  Caller holds the lock.
 * Reports 1 when allowed, 0 when not.
 */
static int
mq_allows(
	const struct posix_mq *queue,
	unsigned want)
{
	const struct ucred *cred;
	unsigned superuser;
	unsigned owner;
	unsigned group;
	unsigned allowed;
	int privileged;
	int member;

	/* A caller without a credential is allowed nothing. */
	cred = cred_current();
	if (cred == NULL)
		return 0;

	/* Asks whether the caller is the superuser. */
	privileged = cred_is_superuser(cred);
	superuser = 0U;
	if (privileged != 0)
		superuser = 1U;

	/* Asks whether the caller owns the queue. */
	owner = 0U;
	if (cred->euid == queue->uid)
		owner = 1U;

	/* Asks whether the caller is in the queue's group. */
	member = cred_in_group(cred, queue->gid);
	group = 0U;
	if (member != 0)
		group = 1U;

	/* Applies the nine mode bits. */
	allowed = ipc_logic_mode_allows(queue->mode, owner, group, superuser, want);
	if (allowed == 0U)
		return 0;

	/* Reports that the access is allowed. */
	return 1;
}

/*
 * Converts a 64-bit user address of the call to a native one.
 *
 * Reports 0, or EFAULT when the value does not fit the address space.
 */
static int
mq_user_address(
	uint64_t value,
	uintptr_t *address)
{
	/* Narrows the value and checks that nothing was lost. */
	*address = (uintptr_t)value;
	if ((uint64_t)*address != value)
		return EFAULT;

	/* Succeeded: the address is usable. */
	return 0;
}

/*
 * Works out when a call stops waiting.
 *
 * A call without the timed flag waits without limit.  A timed call reads an
 * absolute real-time deadline: a nanosecond field outside its range is
 * reported as EINVAL, and a time that has passed as ETIMEDOUT, but only to
 * a call that has to wait, since a call that can finish at once ignores
 * the time.  The deadline is converted to scheduler ticks here, once; a
 * restart converts it again, so the wait is not extended.  A time further
 * ahead than the tick count can hold waits without limit.  Reports 0, or
 * the error of an unreadable clock.
 */
static int
mq_timing(
	const struct kern_posix_mq_xfer *xfer,
	struct posix_mq_timing *timing)
{
	struct timespec now;
	struct timespec relative;
	struct kern_timespec absolute_time;
	struct kern_timespec current_time;
	struct kern_timespec duration;
	uint64_t ticks;
	uint64_t now_ticks;
	int compared;
	int error;

	/* A wait is interruptible, and cancelable when the caller asks. */
	timing->deadline = 0U;
	timing->wait_error = 0;
	timing->flags = WAITQ_INTERRUPTIBLE;
	if ((xfer->flags & KERN_POSIX_MQ_CANCELABLE) != 0U)
		timing->flags |= WAITQ_CANCELABLE;

	/* Without the timed flag there is no time to read. */
	if ((xfer->flags & KERN_POSIX_MQ_TIMED) == 0U)
		return 0;

	/* A nanosecond field outside 0..999999999 is invalid when waiting. */
	if (xfer->timeout_nsec < 0 ||
	    xfer->timeout_nsec >= 1000000000) {
		timing->wait_error = EINVAL;
		return 0;
	}

	/* A negative number of seconds is a time long past. */
	if (xfer->timeout_sec < 0) {
		timing->wait_error = ETIMEDOUT;
		return 0;
	}

	/* Reads the real-time clock. */
	error = kern_clock_gettime(CLOCK_REALTIME, &now);
	if (error != 0)
		return error;

	/* Compares the deadline with the present. */
	absolute_time.tv_sec = xfer->timeout_sec;
	absolute_time.tv_nsec = (int32_t)xfer->timeout_nsec;
	current_time.tv_sec = (int64_t)now.tv_sec;
	current_time.tv_nsec = (int32_t)now.tv_nsec;
	compared = kern_timespec_compare(&absolute_time, &current_time);
	if (compared <= 0) {
		timing->wait_error = ETIMEDOUT;
		return 0;
	}

	/* Takes the time that remains; one the arithmetic cannot hold waits without limit. */
	error = kern_timespec_sub(&absolute_time, &current_time, &duration);
	if (error != 0)
		return 0;

	/* Converts the remaining time to ticks; one past the range waits without limit. */
	relative.tv_sec = (time_t)duration.tv_sec;
	relative.tv_nsec = (long)duration.tv_nsec;
	error = kern_duration_to_ticks_ceil(&relative, &ticks);
	if (error != 0)
		return 0;

	/* Places the deadline that many ticks from now. */
	now_ticks = clock_ticks_ceil();
	error = kern_deadline_after(now_ticks, ticks, &timing->deadline);
	if (error != 0)
		timing->deadline = 0U;

	/* Succeeded: the call knows when to give up. */
	return 0;
}

/*
 * Finds the queue file a descriptor names.
 *
 * Reports 0 with a reference to the file, which the caller closes, or
 * EBADF when the descriptor is not open or is not a message queue.
 */
static int
mq_file_get(
	int descriptor,
	struct file **file)
{
	struct process *process;
	int error;

	/* A call outside a process names no descriptor. */
	*file = NULL;
	if (curthread == NULL)
		return EBADF;

	/* A process without a descriptor table names no descriptor either. */
	process = curthread->proc;
	if (process == NULL || process->fd == NULL)
		return EBADF;

	/* Takes a reference to the file behind the descriptor. */
	error = filedesc_get_file(process->fd, descriptor, file);
	if (error != 0) {
		*file = NULL;
		return EBADF;
	}

	/* A file that is not a queue is not a queue descriptor. */
	if ((*file)->f_ops != &posix_mq_file_ops ||
	    (*file)->f_data == NULL) {
		(void)file_close(*file);
		*file = NULL;
		return EBADF;
	}

	/* Succeeded: the caller holds the file. */
	return 0;
}

/*
 * Prepares a send or a receive: the file, the transfer record and the timing.
 *
 * Reports 0 with the file held (the caller closes it), or the error with
 * nothing held: EBADF for a descriptor that is not a queue or was not
 * opened for the direction, EFAULT for an unreadable record, EINVAL for a
 * flag the call does not define.
 */
static int
mq_transfer_begin(
	const uintptr_t args[6],
	unsigned writing,
	struct file **file,
	struct kern_posix_mq_xfer *xfer,
	struct posix_mq_timing *timing)
{
	unsigned access;
	int error;

	/* Finds the queue the descriptor names. */
	error = mq_file_get((int)args[1], file);
	if (error != 0)
		return error;

	/* A send needs a descriptor opened for writing, a receive one for reading. */
	access = (unsigned)file_status_flags_get(*file) & O_ACCMODE;
	if (writing != 0U && access == O_RDONLY) {
		(void)file_close(*file);
		*file = NULL;
		return EBADF;
	}

	/* A receive needs a descriptor opened for reading. */
	if (writing == 0U && access == O_WRONLY) {
		(void)file_close(*file);
		*file = NULL;
		return EBADF;
	}

	/* Reads the transfer record. */
	error = copyin(args[2], xfer, sizeof(*xfer));
	if (error != 0) {
		(void)file_close(*file);
		*file = NULL;
		return error;
	}

	/* Refuses a flag the call does not define. */
	if ((xfer->flags & ~(KERN_POSIX_MQ_CANCELABLE | KERN_POSIX_MQ_TIMED)) != 0U) {
		(void)file_close(*file);
		*file = NULL;
		return EINVAL;
	}

	/* Works out when the call may stop waiting. */
	error = mq_timing(xfer, timing);
	if (error != 0) {
		(void)file_close(*file);
		*file = NULL;
		return error;
	}

	/* Succeeded: the caller holds the file and may proceed. */
	return 0;
}

/*
 * Waits with the lock held for the queue to change.
 *
 * A receiver is counted while it waits, so a send knows one is there to
 * take the message.  Reports 0 to test again, EINTR or ETIMEDOUT.
 */
static int
mq_wait_locked(
	struct posix_mq *queue,
	unsigned receiving,
	const struct posix_mq_timing *timing)
{
	uint64_t observed;
	int error;

	/* Counts the caller among the receivers that wait. */
	if (receiving != 0U)
		queue->receivers_waiting++;

	/* Sleeps until anything changes, the time passes or a signal arrives. */
	observed = waitq_sequence(&sysv_ipc_waitq);
	error = sysv_ipc_sleep(observed, timing->deadline, timing->flags);

	/* The caller no longer waits. */
	if (receiving != 0U)
		queue->receivers_waiting--;

	/* Reports why the wait ended. */
	if (error != 0)
		return error;

	/* Succeeded: something may have changed, so the caller tests again. */
	return 0;
}

/*
 * The result of one attempt to open that asks the caller to try again.
 *
 * A queue the lookup found was unlinked before the open took the lock, and
 * the open did not take memory for a new one.  It is no error number.
 */
#define MQ_OPEN_RETRY	(-100000)

/*
 * The attempts an open makes while the name keeps changing under it.
 *
 * A retry needs the name to be unlinked between two steps of one call, and
 * the next attempt takes memory for a new queue, so a second retry needs
 * another creator and unlinker to win in turn.
 */
#define MQ_OPEN_ATTEMPTS	8U

/*
 * Opens a queue, creating it when asked.
 *
 * Arguments after the operation: the name, the open flags, the mode and the
 * address of the attributes (0 for the defaults).  The name and the flags
 * are checked here; the attempts are made by mq_open_once.  O_CREAT has
 * no effect on a queue that exists, so only a name that is not bound is
 * created, and only then are the attributes read and checked.
 */
static intptr_t
mq_open(
	const uintptr_t args[6])
{
	struct process *process;
	char name[KERN_POSIX_MQ_NAME_MAX + 2U];
	intptr_t result;
	size_t size;
	unsigned attempt;
	unsigned oflag;
	int error;

	/* A call outside a process has no descriptor table. */
	if (curthread == NULL)
		return -EINVAL;

	/* Without a descriptor table there is nothing to open into. */
	process = curthread->proc;
	if (process == NULL || process->fd == NULL)
		return -EINVAL;

	/* Refuses a flag the call does not define. */
	oflag = (unsigned)args[2];
	if ((oflag & ~(unsigned)(O_ACCMODE | O_CREAT | O_EXCL | O_NONBLOCK)) != 0U)
		return -EINVAL;

	/* Refuses the access mode that does not exist. */
	if ((oflag & O_ACCMODE) == O_ACCMODE)
		return -EINVAL;

	/* Reads the name; one too long to fit is too long. */
	error = copyinstr(args[1], name, sizeof(name), &size);
	if (error != 0)
		return -error;

	/* Checks the name's shape and length. */
	error = ipc_logic_mq_name(name, size - 1U);
	if (error != 0)
		return -error;

	/* Tries again while the name is unlinked between the lookup and the binding. */
	for (attempt = 0U; attempt < MQ_OPEN_ATTEMPTS; attempt++) {
		result = mq_open_once(process, name, oflag, args);
		if (result != MQ_OPEN_RETRY)
			return result;
	}

	/* The name kept changing under the call. */
	return -EAGAIN;
}

/*
 * Tells whether a name is bound to a queue now.
 *
 * Takes the lock itself.  The answer is a hint to save work: the name may
 * change before the caller binds, which mq_open_locked decides again.
 */
static int
mq_exists(
	const char *name)
{
	int found;

	/* Looks the name up under the lock. */
	mutex_lock(&sysv_ipc_lock);

	found = mq_find_locked(name) != NULL;

	mutex_unlock(&sysv_ipc_lock);

	/* Reports whether the name is bound. */
	return found;
}

/*
 * Makes one attempt to open.
 *
 * Everything that can fail without the lock is done before it: for a
 * name that is not bound and is to be created, the attributes are read and
 * checked and the queue's memory is taken; then a descriptor is reserved
 * and a file is made.  Under the lock the name is looked up again and the
 * file is bound to the queue; the descriptor is published last.  Reports
 * MQ_OPEN_RETRY when the name that was bound is gone and a creation was asked.
 */
static intptr_t
mq_open_once(
	struct process *process,
	const char *name,
	unsigned oflag,
	const uintptr_t args[6])
{
	struct kern_posix_mq_attr attr;
	struct filedesc_reservation reservation;
	struct posix_mq *fresh;
	struct file *files[1];
	struct file *file;
	uint64_t reserve;
	unsigned file_flags;
	mode_t mode;
	int descriptor;
	int exists;
	int error;

	/* A creation takes memory only for a name that is not bound. */
	fresh = NULL;
	if ((oflag & O_CREAT) != 0U) {
		exists = mq_exists(name);

		/* An exclusive creation does not accept a name that is bound. */
		if (exists != 0 && (oflag & O_EXCL) != 0U)
			return -EEXIST;

		/* A name that is not bound is created: the attributes are read and checked. */
		if (exists == 0) {
			attr.maxmsg = KERN_POSIX_MQ_DEFAULT_MAXMSG;
			attr.msgsize = KERN_POSIX_MQ_DEFAULT_MSGSIZE;
			if (args[4] != 0U) {
				error = copyin(args[4], &attr, sizeof(attr));
				if (error != 0)
					return -error;
			}

			/* Checks the limits and works out the bytes the queue reserves. */
			error = ipc_logic_mq_attr(attr.maxmsg, attr.msgsize, &reserve);
			if (error != 0)
				return -error;

			/* Takes the memory before the lock; running out is a lack of space. */
			fresh = mq_alloc(name, attr.maxmsg, attr.msgsize, reserve);
			if (fresh == NULL)
				return -ENOSPC;
		}
	}

	/* Reserves the descriptor the call will return. */
	error = filedesc_reserve_many(process->fd, 1U, FILEDESC_CLOEXEC, &reservation);
	if (error != 0) {
		mq_free(fresh);
		return -error;
	}

	/* Makes the file the descriptor will refer to. */
	file_flags = oflag & (O_ACCMODE | O_NONBLOCK);
	error = file_create_pseudo(&posix_mq_file_ops, (int)file_flags, NULL, &file);
	if (error != 0) {
		filedesc_abort_reserved(&reservation);
		mq_free(fresh);
		return -error;
	}

	/* The creation mask removes bits from the mode a new queue is given. */
	mode = (mode_t)args[3] & ~process->umask & 0777U;

	/* Binds the name to a queue and the file to the queue. */
	mutex_lock(&sysv_ipc_lock);

	error = mq_open_locked(name, oflag, mode, &fresh, file);

	mutex_unlock(&sysv_ipc_lock);

	/* Gives back the memory an existing queue or a failure made unnecessary. */
	mq_free(fresh);

	/* Abandons an open that failed. */
	if (error != 0) {
		filedesc_abort_reserved(&reservation);
		(void)file_close(file);
		if (error == MQ_OPEN_RETRY)
			return MQ_OPEN_RETRY;
		return -error;
	}

	/* Publishes the descriptor. */
	files[0] = file;
	error = filedesc_commit_reserved(&reservation, files, &descriptor);
	if (error != 0) {
		filedesc_abort_reserved(&reservation);
		(void)file_close(file);
		return -error;
	}

	/* Succeeded: the descriptor refers to the queue. */
	return descriptor;
}

/*
 * Looks up or creates the queue for an open and binds the file to it.
 *
 * Caller holds the lock.  An existing queue is checked for the exclusive
 * flag and for the caller's access; a missing one is created from *fresh
 * (which becomes NULL when it is used) when the open asked for creation.
 * On success the file holds one reference to the queue.  A missing name
 * with a creation asked and no memory ready (the name was bound when the
 * caller decided) reports MQ_OPEN_RETRY and changes nothing.
 */
static int
mq_open_locked(
	const char *name,
	unsigned oflag,
	mode_t mode,
	struct posix_mq **fresh,
	struct file *file)
{
	const struct ucred *cred;
	struct posix_mq *queue;
	unsigned access;
	unsigned want;
	uint32_t slot;
	int allowed;

	/* Looks for the name. */
	queue = mq_find_locked(name);
	if (queue != NULL) {
		/* An exclusive create does not accept an existing name. */
		if ((oflag & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL))
			return EEXIST;

		/* Works out the access the caller asks for. */
		access = oflag & O_ACCMODE;
		want = 0U;
		if (access == O_RDONLY || access == O_RDWR)
			want |= IPC_LOGIC_READ;

		/* A queue opened for writing needs the write permission. */
		if (access == O_WRONLY || access == O_RDWR)
			want |= IPC_LOGIC_WRITE;

		/* Refuses a caller the queue's mode does not allow. */
		allowed = mq_allows(queue, want);
		if (allowed == 0)
			return EACCES;

		/* The file takes a hold on the queue. */
		queue->refs++;
		file->f_data = queue;

		/* Succeeded: the open found the queue. */
		return 0;
	}

	/* A missing name is created only when asked. */
	if ((oflag & O_CREAT) == 0U)
		return ENOENT;

	/* The name was bound when memory was decided and is gone: the caller starts again. */
	if (*fresh == NULL)
		return MQ_OPEN_RETRY;

	/* Takes the first free slot of the name table. */
	for (slot = 0U; slot < KERN_POSIX_MQ_SLOTS; slot++) {
		if (mq_table[slot] == NULL)
			break;
	}

	/* Refuses a creation when the name table is full. */
	if (slot == KERN_POSIX_MQ_SLOTS)
		return ENOSPC;

	/* Refuses a queue that would pass the system-wide limit. */
	if (mq_reserved + (*fresh)->reserve > KERN_POSIX_MQ_TOTAL_BYTES_MAX)
		return ENOSPC;

	/* The owner is the caller; the mode has lost the bits of the creation mask. */
	queue = *fresh;
	*fresh = NULL;
	cred = cred_current();
	if (cred != NULL) {
		queue->uid = cred->euid;
		queue->gid = cred->egid;
	}

	/* Records the permission bits. */
	queue->mode = (uint32_t)mode;

	/* Binds the name and counts the queue's bytes. */
	mq_table[slot] = queue;
	queue->list_next = mq_list;
	mq_list = queue;
	mq_reserved += queue->reserve;

	/* The name already holds one reference; the file takes another. */
	queue->refs++;
	file->f_data = queue;

	/* Succeeded: the open created the queue. */
	return 0;
}

/*
 * Removes a queue's name.
 *
 * The queue goes on living for the files that have it open.  Only the
 * owner and the superuser may remove a name.
 */
static intptr_t
mq_unlink(
	const uintptr_t args[6])
{
	struct posix_mq *dead;
	char name[KERN_POSIX_MQ_NAME_MAX + 2U];
	size_t size;
	int error;

	/* Reads the name. */
	error = copyinstr(args[1], name, sizeof(name), &size);
	if (error != 0)
		return -error;

	/* Checks the name's shape and length. */
	error = ipc_logic_mq_name(name, size - 1U);
	if (error != 0)
		return -error;

	/* Unbinds the name under the lock; a queue nobody holds comes back in dead. */
	dead = NULL;
	mutex_lock(&sysv_ipc_lock);

	error = mq_unlink_locked(name, &dead);

	mutex_unlock(&sysv_ipc_lock);

	/* Releases a queue nobody holds, outside the lock. */
	if (dead != NULL)
		mq_free(dead);

	/* Reports why the name was not removed. */
	if (error != 0)
		return -error;

	/* Succeeded: the name is gone. */
	return 0;
}

/*
 * Unbinds a name; caller holds the lock.
 *
 * Reports ENOENT for an unbound name and EACCES for a caller that is not
 * the queue's owner (as for a file in a directory with the sticky bit).
 * A queue nobody holds any more is returned through dead.
 */
static int
mq_unlink_locked(
	const char *name,
	struct posix_mq **dead)
{
	const struct ucred *cred;
	struct posix_mq *queue;
	uint32_t slot;
	int privileged;

	/* Looks for the name. */
	queue = mq_find_locked(name);
	if (queue == NULL)
		return ENOENT;

	/* Only the owner or the superuser may remove the name. */
	cred = cred_current();
	if (cred == NULL)
		return EACCES;

	/* Anyone but the owner needs the superuser's privilege. */
	privileged = cred_is_superuser(cred);
	if (privileged == 0 && cred->euid != queue->uid)
		return EACCES;

	/* Frees the slot of the name table. */
	for (slot = 0U; slot < KERN_POSIX_MQ_SLOTS; slot++) {
		if (mq_table[slot] == queue)
			mq_table[slot] = NULL;
	}

	/* The queue lives on until its last file closes. */
	queue->unlinked = 1U;
	*dead = mq_unref_locked(queue);

	/* Succeeded: the name is unbound. */
	return 0;
}

/*
 * Sends a message.
 *
 * Arguments after the operation: the descriptor and the transfer record.
 */
static intptr_t
mq_send(
	const uintptr_t args[6])
{
	struct kern_posix_mq_xfer xfer;
	struct posix_mq_timing timing;
	struct file *file;
	int error;

	/* Finds the queue, reads the record and works out the timing. */
	error = mq_transfer_begin(args, 1U, &file, &xfer, &timing);
	if (error != 0)
		return -error;

	/* Sends the message. */
	error = mq_send_file(file, &xfer, &timing);

	/* Releases the file. */
	(void)file_close(file);

	/* Reports why the message was not sent. */
	if (error != 0)
		return -error;

	/* Succeeded: the message is queued. */
	return 0;
}

/*
 * Queues the message of a transfer record on the file's queue.
 *
 * It takes a free frame, waiting for one when the queue is full and the
 * descriptor may block, copies the text in without the lock, and puts the
 * frame in its place by priority.  When the message makes an empty queue
 * non-empty with a registration and no receiver waiting, the registration
 * is delivered once the lock is released.
 */
static int
mq_send_file(
	struct file *file,
	const struct kern_posix_mq_xfer *xfer,
	const struct posix_mq_timing *timing)
{
	struct posix_mq *queue;
	struct posix_mq_frame *frame;
	struct posix_mq_notice notice;
	uintptr_t address;
	uint32_t position;
	uint32_t count_before;
	unsigned registered;
	unsigned due;
	int status_flags;
	int error;

	/* Refuses a message the queue's slots cannot hold, and a priority past the limit. */
	queue = file->f_data;
	if (xfer->length > (uint64_t)queue->msgsize)
		return EMSGSIZE;

	/* A priority past the limit is not one a queue orders. */
	if (xfer->priority >= KERN_POSIX_MQ_PRIO_MAX)
		return EINVAL;

	/* Locates the user's text. */
	error = mq_user_address(xfer->buffer, &address);
	if (error != 0)
		return error;

	/* Takes a free frame, waiting for one when the queue is full. */
	mutex_lock(&sysv_ipc_lock);

	while (queue->free_count == 0U) {
		/* A descriptor that does not block reports a full queue. */
		status_flags = file_status_flags_get(file);
		if ((status_flags & O_NONBLOCK) != 0) {
			mutex_unlock(&sysv_ipc_lock);
			return EAGAIN;
		}

		/* A bad or past time ends the wait before it starts. */
		if (timing->wait_error != 0) {
			error = timing->wait_error;
			mutex_unlock(&sysv_ipc_lock);
			return error;
		}

		/* Waits for a receive to free a frame. */
		error = mq_wait_locked(queue, 0U, timing);
		if (error != 0) {
			mutex_unlock(&sysv_ipc_lock);
			return error;
		}
	}

	/* Takes the free frame; the sender owns it until it is queued. */
	queue->free_count--;
	frame = queue->free[queue->free_count];

	mutex_unlock(&sysv_ipc_lock);

	/* Copies the text into the frame; the copy may fault and sleep. */
	if (xfer->length != 0U) {
		error = copyin(address, frame->text, (size_t)xfer->length);
		if (error != 0) {
			/* Gives the frame back, and tells the senders that wait for one. */
			mutex_lock(&sysv_ipc_lock);

			queue->free[queue->free_count] = frame;
			queue->free_count++;
			waitq_wake_all(&sysv_ipc_waitq);

			mutex_unlock(&sysv_ipc_lock);

			/* Reports why the text could not be read. */
			return error;
		}
	}

	/* Records the message's length and priority in the frame. */
	frame->length = (size_t)xfer->length;
	frame->priority = xfer->priority;

	/* Puts the frame in its place by priority and wakes the receivers. */
	notice.process = NULL;
	mutex_lock(&sysv_ipc_lock);

	position = ipc_logic_mq_insert_at(queue->priorities, queue->count, xfer->priority);
	kern_memmove(&queue->queue[position + 1U], &queue->queue[position],
	    (size_t)(queue->count - position) * sizeof(queue->queue[0]));
	kern_memmove(&queue->priorities[position + 1U], &queue->priorities[position],
	    (size_t)(queue->count - position) * sizeof(queue->priorities[0]));
	queue->queue[position] = frame;
	queue->priorities[position] = xfer->priority;
	count_before = queue->count;
	queue->count++;

	/* Asks whether the registration waits for this message. */
	registered = 0U;
	if (queue->notify_process != NULL)
		registered = 1U;

	/* Takes the registration out when it does. */
	due = ipc_logic_mq_notify_due(count_before, registered, queue->receivers_waiting);
	if (due != 0U)
		mq_notice_take_locked(queue, &notice);

	/* Wakes every receiver and every sender; each tests its condition again. */
	waitq_wake_all(&sysv_ipc_waitq);

	mutex_unlock(&sysv_ipc_lock);

	/* Delivers the notification outside the lock. */
	mq_notice_send(&notice);

	/* Succeeded: the message is queued. */
	return 0;
}

/*
 * Receives the first message, which has the highest priority.
 *
 * Arguments after the operation: the descriptor and the transfer record.
 * Reports the message's length.
 */
static intptr_t
mq_receive(
	const uintptr_t args[6])
{
	struct kern_posix_mq_xfer xfer;
	struct posix_mq_timing timing;
	struct file *file;
	intptr_t length;
	int error;

	/* Finds the queue, reads the record and works out the timing. */
	error = mq_transfer_begin(args, 0U, &file, &xfer, &timing);
	if (error != 0)
		return -error;

	/* Receives the message. */
	length = mq_receive_file(file, args[2], &xfer, &timing);

	/* Releases the file. */
	(void)file_close(file);

	/* Reports the length, or why nothing was received. */
	return length;
}

/*
 * Takes the first message of the file's queue and copies it out.
 *
 * It waits for a message when the queue is empty and the descriptor may
 * block, takes the frame out under the lock, copies the text and the
 * priority out without it, and gives the frame back.  A copy that faults
 * loses the message, which is already out of the queue.  Reports the
 * length or a negative error number.
 */
static intptr_t
mq_receive_file(
	struct file *file,
	uintptr_t xfer_address,
	const struct kern_posix_mq_xfer *xfer,
	const struct posix_mq_timing *timing)
{
	struct posix_mq *queue;
	struct posix_mq_frame *frame;
	uintptr_t address;
	size_t length;
	uint32_t priority;
	int status_flags;
	int error;

	/* The buffer must hold the longest message the queue can carry. */
	queue = file->f_data;
	if (xfer->length < (uint64_t)queue->msgsize)
		return -EMSGSIZE;

	/* Locates the user's buffer. */
	error = mq_user_address(xfer->buffer, &address);
	if (error != 0)
		return -error;

	/* Waits for a message when there is none. */
	mutex_lock(&sysv_ipc_lock);

	while (queue->count == 0U) {
		/* A descriptor that does not block reports an empty queue. */
		status_flags = file_status_flags_get(file);
		if ((status_flags & O_NONBLOCK) != 0) {
			mutex_unlock(&sysv_ipc_lock);
			return -EAGAIN;
		}

		/* A bad or past time ends the wait before it starts. */
		if (timing->wait_error != 0) {
			error = timing->wait_error;
			mutex_unlock(&sysv_ipc_lock);
			return -error;
		}

		/* Waits for a send to queue a message. */
		error = mq_wait_locked(queue, 1U, timing);
		if (error != 0) {
			mutex_unlock(&sysv_ipc_lock);
			return -error;
		}
	}

	/* Takes the first frame out of the queue. */
	frame = queue->queue[0];
	priority = queue->priorities[0];
	length = frame->length;
	queue->count--;
	kern_memmove(&queue->queue[0], &queue->queue[1],
	    (size_t)queue->count * sizeof(queue->queue[0]));
	kern_memmove(&queue->priorities[0], &queue->priorities[1],
	    (size_t)queue->count * sizeof(queue->priorities[0]));

	mutex_unlock(&sysv_ipc_lock);

	/* Copies the text out; a fault loses the message, as a lost pipe read does. */
	error = 0;
	if (length != 0U)
		error = copyout(frame->text, address, length);

	/* Gives the frame back, and tells the senders that wait for one. */
	mutex_lock(&sysv_ipc_lock);

	queue->free[queue->free_count] = frame;
	queue->free_count++;
	waitq_wake_all(&sysv_ipc_waitq);

	mutex_unlock(&sysv_ipc_lock);

	/* Reports the failed copy. */
	if (error != 0)
		return -error;

	/* Writes the priority into the caller's record. */
	error = copyout(&priority, xfer_address + offsetof(struct kern_posix_mq_xfer, priority), sizeof(priority));
	if (error != 0)
		return -error;

	/* Succeeded: reports the message's length. */
	return (intptr_t)length;
}

/*
 * Fills an attribute record from the file's queue.
 *
 * The flags are the descriptor's own non-blocking mode; the current count is
 * the slots not free.
 */
static void
mq_fill_attr(
	struct file *file,
	struct kern_posix_mq_attr *attr)
{
	struct posix_mq *queue;
	int status_flags;

	/* Reads the descriptor's mode, which does not need the lock. */
	status_flags = file_status_flags_get(file);
	queue = file->f_data;
	kern_memset(attr, 0, sizeof(*attr));
	attr->flags = (int64_t)(status_flags & O_NONBLOCK);

	/* Reads the queue's shape and fill under the lock. */
	mutex_lock(&sysv_ipc_lock);

	attr->maxmsg = queue->maxmsg;
	attr->msgsize = queue->msgsize;
	attr->curmsgs = queue->maxmsg - (int64_t)queue->free_count;

	mutex_unlock(&sysv_ipc_lock);
}

/*
 * Reports a queue's attributes.
 *
 * Arguments after the operation: the descriptor and the address of the
 * record to fill.
 */
static intptr_t
mq_getattr(
	const uintptr_t args[6])
{
	struct kern_posix_mq_attr attr;
	struct file *file;
	int error;

	/* Finds the queue the descriptor names. */
	error = mq_file_get((int)args[1], &file);
	if (error != 0)
		return -error;

	/* Reads the attributes. */
	mq_fill_attr(file, &attr);

	/* Releases the file. */
	(void)file_close(file);

	/* Writes the record out. */
	error = copyout(&attr, args[2], sizeof(attr));
	if (error != 0)
		return -error;

	/* Succeeded: the caller has the attributes. */
	return 0;
}

/*
 * Changes the descriptor's non-blocking mode and reports the attributes it had.
 *
 * Arguments after the operation: the descriptor, the new attributes and the
 * address of the record for the old ones (0 for none).  Only the flags'
 * non-blocking bit is taken from the new attributes.  The old attributes
 * are written before the change, so a record that cannot be written leaves
 * the mode as it was.
 */
static intptr_t
mq_setattr(
	const uintptr_t args[6])
{
	struct kern_posix_mq_attr attr;
	struct kern_posix_mq_attr old;
	struct file *file;
	int mode;
	int error;

	/* Finds the queue the descriptor names. */
	error = mq_file_get((int)args[1], &file);
	if (error != 0)
		return -error;

	/* Reads the new attributes. */
	error = copyin(args[2], &attr, sizeof(attr));
	if (error != 0) {
		(void)file_close(file);
		return -error;
	}

	/* Writes the old attributes out first, when the caller wants them. */
	if (args[3] != 0U) {
		mq_fill_attr(file, &old);
		error = copyout(&old, args[3], sizeof(old));
		if (error != 0) {
			(void)file_close(file);
			return -error;
		}
	}

	/* Makes the descriptor non-blocking or blocking; the file may be shared with a forked process. */
	mode = 0;
	if ((attr.flags & O_NONBLOCK) != 0)
		mode = O_NONBLOCK;

	/* Stores the new mode in the file. */
	file_status_flags_update(file, O_NONBLOCK, mode);

	/* Releases the file. */
	(void)file_close(file);

	/* Succeeded: the mode is changed. */
	return 0;
}

/*
 * Registers or removes the caller's notification of a message arrival.
 *
 * Arguments after the operation: the descriptor and the address of the
 * registration (0 to remove the caller's own, which succeeds when there is
 * none).
 */
static intptr_t
mq_notify(
	const uintptr_t args[6])
{
	struct kern_posix_mq_notify notify;
	struct posix_mq *queue;
	struct process *process;
	struct process *held;
	struct file *file;
	int error;

	/* Finds the queue the descriptor names. */
	error = mq_file_get((int)args[1], &file);
	if (error != 0)
		return -error;

	/* Names the queue and the calling process. */
	queue = file->f_data;
	process = curthread->proc;

	/* Without a record the caller's registration, made through any file, is removed. */
	if (args[2] == 0U) {
		held = NULL;
		mutex_lock(&sysv_ipc_lock);

		if (queue->notify_process != NULL && queue->notify_process == process) {
			held = queue->notify_process;
			queue->notify_process = NULL;
			queue->notify_file = NULL;
		}

		mutex_unlock(&sysv_ipc_lock);

		/* Releases the reference outside the lock. */
		if (held != NULL) {
			process_release(held);
		}

		/* Releases the file. */
		(void)file_close(file);

		/* Succeeded: the caller has no registration here. */
		return 0;
	}

	/* Reads the registration. */
	error = copyin(args[2], &notify, sizeof(notify));
	if (error != 0) {
		(void)file_close(file);
		return -error;
	}

	/* Registers it. */
	error = mq_notify_register(file, &notify);
	(void)file_close(file);

	/* Reports why the registration was refused. */
	if (error != 0)
		return -error;

	/* Succeeded: the caller will be notified. */
	return 0;
}

/*
 * Registers a notification on the file's queue.
 *
 * Reports EINVAL for a kind or a signal number the call does not define
 * (the highest signal number is the C library's own and may not be asked
 * for), and EBUSY when a process, the caller included, is registered
 * already.  A thread notification names no signal; the kernel supplies the
 * one the C library listens on.
 */
static int
mq_notify_register(
	struct file *file,
	const struct kern_posix_mq_notify *notify)
{
	struct posix_mq *queue;
	struct process *process;

	/* Refuses a kind that does not exist. */
	if (notify->kind != KERN_POSIX_MQ_NOTIFY_NONE &&
	    notify->kind != KERN_POSIX_MQ_NOTIFY_SIGNAL &&
	    notify->kind != KERN_POSIX_MQ_NOTIFY_THREAD)
		return EINVAL;

	/* A signal notification names a signal below the one the library keeps for itself. */
	if (notify->kind == KERN_POSIX_MQ_NOTIFY_SIGNAL &&
	    (notify->signo < 1 || notify->signo > SIGRTMAX))
		return EINVAL;

	/* Registers the caller unless somebody is. */
	queue = file->f_data;
	process = curthread->proc;
	mutex_lock(&sysv_ipc_lock);

	if (queue->notify_process != NULL) {
		mutex_unlock(&sysv_ipc_lock);
		return EBUSY;
	}

	/* The registration holds a reference to the process until it is delivered or removed. */
	process_ref(process);
	queue->notify_process = process;
	queue->notify_file = file;
	queue->notify_kind = notify->kind;
	queue->notify_signo = notify->signo;
	queue->notify_value = notify->value;

	mutex_unlock(&sysv_ipc_lock);

	/* Succeeded: the caller is registered. */
	return 0;
}
