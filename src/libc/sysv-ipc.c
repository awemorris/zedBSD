/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * System V semaphores, message queues and shared memory.
 *
 * Each function is a thin wrapper over the kernel's three system calls
 * (uapi/sysv-ipc.h).  The wrapper only reshapes the arguments and, where
 * the kernel exchanges a description of an object, converts between the
 * public structure and the fixed-width one.
 */

#include "syscall.h"
#include "sysv-ipc.h"
#include <uapi/syscall.h>
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/ipc-slot.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>

/*
 * The public names and the kernel's names for the flags and the commands
 * are the same numbers, because the flags are passed through unchanged.
 */
_Static_assert(IPC_CREAT == KERN_IPC_CREAT, "IPC_CREAT");
_Static_assert(IPC_EXCL == KERN_IPC_EXCL, "IPC_EXCL");
_Static_assert(IPC_NOWAIT == KERN_IPC_NOWAIT, "IPC_NOWAIT");
_Static_assert(IPC_RMID == KERN_IPC_RMID, "IPC_RMID");
_Static_assert(IPC_SET == KERN_IPC_SET, "IPC_SET");
_Static_assert(IPC_STAT == KERN_IPC_STAT, "IPC_STAT");
_Static_assert(SEM_UNDO == KERN_SEM_UNDO, "SEM_UNDO");
_Static_assert(GETPID == KERN_SEM_GETPID, "GETPID");
_Static_assert(GETVAL == KERN_SEM_GETVAL, "GETVAL");
_Static_assert(GETALL == KERN_SEM_GETALL, "GETALL");
_Static_assert(GETNCNT == KERN_SEM_GETNCNT, "GETNCNT");
_Static_assert(GETZCNT == KERN_SEM_GETZCNT, "GETZCNT");
_Static_assert(SETVAL == KERN_SEM_SETVAL, "SETVAL");
_Static_assert(SETALL == KERN_SEM_SETALL, "SETALL");
_Static_assert(MSG_NOERROR == KERN_MSG_NOERROR, "MSG_NOERROR");
_Static_assert(MSG_EXCEPT == KERN_MSG_EXCEPT, "MSG_EXCEPT");
_Static_assert(SHM_RDONLY == KERN_SHM_RDONLY, "SHM_RDONLY");
_Static_assert(SHM_RND == KERN_SHM_RND, "SHM_RND");

/*
 * A public sembuf is handed to the kernel as it is, so it must have the
 * kernel's size and field positions.  The semaphore array of GETALL and
 * SETALL is likewise handed over as it is, and holds 16-bit values.
 */
_Static_assert(sizeof(struct sembuf) == sizeof(struct kern_sembuf), "sembuf size");
_Static_assert(offsetof(struct sembuf, sem_num) == offsetof(struct kern_sembuf, num), "sem_num offset");
_Static_assert(offsetof(struct sembuf, sem_op) == offsetof(struct kern_sembuf, op), "sem_op offset");
_Static_assert(offsetof(struct sembuf, sem_flg) == offsetof(struct kern_sembuf, flg), "sem_flg offset");
_Static_assert(sizeof(unsigned short) == sizeof(uint16_t), "semaphore array element");

/*
 * Cancellation hooks of the thread library.
 *
 * A program that does not use threads links without the thread library, so
 * these are weak and a null test says that no thread can be cancelled.
 */
extern void __pthread_cancel_point(void) __attribute__((weak));
extern int __pthread_cancel_enabled(void) __attribute__((weak));

/* Forward declarations of the static functions. */
static intptr_t sysv_call(uint32_t number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f);
static void sysv_cancel_point(void);
static uint32_t sysv_message_control(void);
static int sysv_facility_number(int facility, uint32_t *number);
static int sysv_description_call(uint32_t number, int id, int command, void *kernel_ds);

/*
 * Returns the identifier of the semaphore set a key names, making one when
 * the flags ask for it.
 */
int
semget(
	key_t key,
	int nsems,
	int flags)
{
	intptr_t result;

	/* Asks the kernel for the set. */
	result = sysv_call(KERN_SYS_sysv_sem, KERN_SYSV_GET, (uintptr_t)key, (uintptr_t)nsems, (uintptr_t)flags, 0, 0);
	if (result < 0)
		return -1;

	/* Succeeded: reports the identifier. */
	return (int)result;
}

/*
 * Applies a set of operations to a semaphore set in one step.
 *
 * The count is a size_t, but the kernel takes 32 bits and allows far fewer
 * operations, so a larger count is refused here instead of being cut.
 */
int
semop(
	int id,
	struct sembuf *sops,
	size_t nsops)
{
	intptr_t result;

	/* Refuses a count the kernel's 32-bit count could not carry. */
	if ((uint64_t)nsops > UINT32_MAX) {
		errno = E2BIG;
		return -1;
	}

	/* Asks the kernel to apply the operations. */
	result = sysv_call(KERN_SYS_sysv_sem, KERN_SYSV_SEM_OP, (uintptr_t)id, (uintptr_t)sops, (uintptr_t)nsops, 0, 0);
	if (result < 0)
		return -1;

	/* Succeeded: every operation was applied. */
	return 0;
}

/*
 * Runs a control command on a semaphore set or on one semaphore of it.
 *
 * The fourth argument is read only by the commands that take one, and its
 * type depends on the command: an int for SETVAL, an array of unsigned
 * short for GETALL and SETALL, and a semid_ds pointer for IPC_STAT and
 * IPC_SET.  The other commands never read it.
 */
int
semctl(
	int id,
	int semnum,
	int command,
	...)
{
	va_list arguments;
	struct kern_semid_ds kernel_ds;
	struct semid_ds *ds;
	uintptr_t argument;
	intptr_t result;
	int value;

	/* The commands that take no fourth argument pass nothing. */
	argument = 0;
	ds = NULL;

	/* Reads the fourth argument for the commands that have one. */
	switch (command) {
	case SETVAL:
		va_start(arguments, command);
		value = va_arg(arguments, int);
		va_end(arguments);
		argument = (uintptr_t)value;
		break;
	case GETALL:
	case SETALL:
		va_start(arguments, command);
		argument = (uintptr_t)va_arg(arguments, unsigned short *);
		va_end(arguments);
		break;
	case IPC_STAT:
	case IPC_SET:
		va_start(arguments, command);
		ds = va_arg(arguments, struct semid_ds *);
		va_end(arguments);
		break;
	default:
		break;
	}

	/* Refuses a missing description before it is read or written. */
	if ((command == IPC_STAT || command == IPC_SET) && ds == NULL) {
		errno = EFAULT;
		return -1;
	}

	/* Converts the description the caller gives to the kernel's form. */
	if (command == IPC_SET) {
		__sysv_sem_to_kern(&kernel_ds, ds);
		argument = (uintptr_t)&kernel_ds;
	}

	/* Lets the kernel fill its own form of the description. */
	if (command == IPC_STAT)
		argument = (uintptr_t)&kernel_ds;

	/* Asks the kernel to run the command. */
	result = sysv_call(KERN_SYS_sysv_sem, KERN_SYSV_CTL, (uintptr_t)id, (uintptr_t)semnum, (uintptr_t)command, argument, 0);
	if (result < 0)
		return -1;

	/* Converts the description the kernel filled to the caller's form. */
	if (command == IPC_STAT)
		__sysv_sem_from_kern(ds, &kernel_ds);

	/* Succeeded: reports 0 or the value the command asked for. */
	return (int)result;
}

/*
 * Returns the identifier of the message queue a key names, making one when
 * the flags ask for it.
 */
int
msgget(
	key_t key,
	int flags)
{
	intptr_t result;

	/* Asks the kernel for the queue. */
	result = sysv_call(KERN_SYS_sysv_msg, KERN_SYSV_GET, (uintptr_t)key, (uintptr_t)flags, 0, 0, 0);
	if (result < 0)
		return -1;

	/* Succeeded: reports the identifier. */
	return (int)result;
}

/*
 * Runs a control command on a message queue.
 *
 * An IPC_RMID takes no description, so a null one is accepted for it.
 */
int
msgctl(
	int id,
	int command,
	struct msqid_ds *ds)
{
	struct kern_msqid_ds kernel_ds;
	void *description;
	int status;

	/* Refuses a missing description before it is read or written. */
	if ((command == IPC_STAT || command == IPC_SET) && ds == NULL) {
		errno = EFAULT;
		return -1;
	}

	/* Converts the description the caller gives to the kernel's form. */
	if (command == IPC_SET)
		__sysv_msg_to_kern(&kernel_ds, ds);

	/* Chooses the description the kernel works on: only these two commands have one. */
	description = NULL;
	if (command == IPC_SET || command == IPC_STAT)
		description = &kernel_ds;

	/* Asks the kernel to run the command. */
	status = sysv_description_call(KERN_SYS_sysv_msg, id, command, description);
	if (status < 0)
		return -1;

	/* Converts the description the kernel filled to the caller's form. */
	if (command == IPC_STAT)
		__sysv_msg_from_kern(ds, &kernel_ds);

	/* Succeeded: the command is done. */
	return 0;
}

/*
 * Sends a message to a queue.
 *
 * The message is a long type followed by the text.  A send that waits for
 * room is a cancellation point, so a pending cancel ends it and so does one
 * that arrives while it waits.
 */
int
msgsnd(
	int id,
	const void *msgp,
	size_t size,
	int flags)
{
	struct kern_sysv_msg_args args;
	const long *type;
	intptr_t result;
	int saved_errno;

	/* Refuses a missing message before the type is read from it. */
	if (msgp == NULL) {
		errno = EFAULT;
		return -1;
	}

	/* Describes the message: its type, then the text that follows the type. */
	type = (const long *)msgp;
	args.type = (int64_t)*type;
	args.text = (uintptr_t)msgp + sizeof(long);
	args.size = (uint64_t)size;
	args.flags = (uint32_t)flags;
	args.control = sysv_message_control();

	/* Acts on a cancel that is already pending. */
	sysv_cancel_point();

	/* Asks the kernel to queue the message. */
	result = sysv_call(KERN_SYS_sysv_msg, KERN_SYSV_MSG_SND, (uintptr_t)id, (uintptr_t)&args, 0, 0, 0);
	saved_errno = errno;

	/* Acts on a cancel that arrived while the call ran, whether it failed or not. */
	sysv_cancel_point();
	errno = saved_errno;
	if (result < 0)
		return -1;

	/* Succeeded: the message is in the queue. */
	return 0;
}

/*
 * Receives a message from a queue.
 *
 * The type of the message goes to the long at the start of the buffer and
 * its text after it.  Like msgsnd, a receive is a cancellation point.
 */
ssize_t
msgrcv(
	int id,
	void *msgp,
	size_t size,
	long msgtyp,
	int flags)
{
	struct kern_sysv_msg_args args;
	long *type;
	intptr_t result;
	int saved_errno;

	/* Refuses a missing buffer before the type is written to it. */
	if (msgp == NULL) {
		errno = EFAULT;
		return -1;
	}

	/* Describes the request: the wanted type, and where the text goes. */
	args.type = (int64_t)msgtyp;
	args.text = (uintptr_t)msgp + sizeof(long);
	args.size = (uint64_t)size;
	args.flags = (uint32_t)flags;
	args.control = sysv_message_control();

	/* Acts on a cancel that is already pending. */
	sysv_cancel_point();

	/* Asks the kernel for a message. */
	result = sysv_call(KERN_SYS_sysv_msg, KERN_SYSV_MSG_RCV, (uintptr_t)id, (uintptr_t)&args, 0, 0, 0);
	saved_errno = errno;

	/* Acts on a cancel that arrived while the call ran, whether it failed or not. */
	sysv_cancel_point();
	errno = saved_errno;
	if (result < 0)
		return -1;

	/* Writes back the type of the message the kernel took. */
	type = (long *)msgp;
	*type = (long)args.type;

	/* Succeeded: reports how many bytes of text were placed. */
	return (ssize_t)result;
}

/*
 * Returns the identifier of the shared memory segment a key names, making
 * one when the flags ask for it.
 */
int
shmget(
	key_t key,
	size_t size,
	int flags)
{
	intptr_t result;

	/* Asks the kernel for the segment. */
	result = sysv_call(KERN_SYS_sysv_shm, KERN_SYSV_GET, (uintptr_t)key, (uintptr_t)size, (uintptr_t)flags, 0, 0);
	if (result < 0)
		return -1;

	/* Succeeded: reports the identifier. */
	return (int)result;
}

/*
 * Attaches a shared memory segment to the address space.
 *
 * Reports the address it was attached at, or SHM_FAILED with errno set.
 */
void *
shmat(
	int id,
	const void *address,
	int flags)
{
	intptr_t result;

	/*
	 * Asks the kernel to map the segment.  A failure is exactly -1; the
	 * test is not "negative" because an address in the upper half of a
	 * 32-bit address space is a negative number.
	 */
	result = sysv_call(KERN_SYS_sysv_shm, KERN_SYSV_SHM_AT, (uintptr_t)id, (uintptr_t)address, (uintptr_t)flags, 0, 0);
	if (result == (intptr_t)-1)
		return SHM_FAILED;

	/* Succeeded: reports the address of the attached segment. */
	return (void *)(uintptr_t)result;
}

/* Detaches the shared memory segment attached at an address. */
int
shmdt(
	const void *address)
{
	intptr_t result;

	/* Asks the kernel to unmap the segment. */
	result = sysv_call(KERN_SYS_sysv_shm, KERN_SYSV_SHM_DT, (uintptr_t)address, 0, 0, 0, 0);
	if (result < 0)
		return -1;

	/* Succeeded: the segment is detached. */
	return 0;
}

/*
 * Runs a control command on a shared memory segment.
 *
 * An IPC_RMID takes no description, so a null one is accepted for it.
 */
int
shmctl(
	int id,
	int command,
	struct shmid_ds *ds)
{
	struct kern_shmid_ds kernel_ds;
	void *description;
	int status;

	/* Refuses a missing description before it is read or written. */
	if ((command == IPC_STAT || command == IPC_SET) && ds == NULL) {
		errno = EFAULT;
		return -1;
	}

	/* Converts the description the caller gives to the kernel's form. */
	if (command == IPC_SET)
		__sysv_shm_to_kern(&kernel_ds, ds);

	/* Chooses the description the kernel works on: only these two commands have one. */
	description = NULL;
	if (command == IPC_SET || command == IPC_STAT)
		description = &kernel_ds;

	/* Asks the kernel to run the command. */
	status = sysv_description_call(KERN_SYS_sysv_shm, id, command, description);
	if (status < 0)
		return -1;

	/* Converts the description the kernel filled to the caller's form. */
	if (command == IPC_STAT)
		__sysv_shm_from_kern(ds, &kernel_ds);

	/* Succeeded: the command is done. */
	return 0;
}

/*
 * Returns the number of slots in the table of a facility.
 *
 * It is zedBSD's own call, for ipcs, which walks every slot of a table.
 */
int
__ipc_slot_count(
	int facility)
{
	uint32_t number;
	intptr_t result;
	int found;

	/* Finds the system call that serves the facility. */
	found = sysv_facility_number(facility, &number);
	if (found < 0)
		return -1;

	/* Asks the kernel how many slots the table has. */
	result = sysv_call(number, KERN_SYSV_SLOT_COUNT, 0, 0, 0, 0, 0);
	if (result < 0)
		return -1;

	/* Succeeded: reports the number of slots. */
	return (int)result;
}

/*
 * Fills a description from one slot of a facility's table.
 *
 * It is zedBSD's own call, for ipcs.  The description is the kernel's
 * fixed-width form, not the public one, and the identifier of the object
 * in the slot is reported.
 */
int
__ipc_stat_slot(
	int facility,
	int slot,
	void *kern_ds)
{
	uint32_t number;
	intptr_t result;
	int found;

	/* Finds the system call that serves the facility. */
	found = sysv_facility_number(facility, &number);
	if (found < 0)
		return -1;

	/* Asks the kernel to describe the object in the slot. */
	result = sysv_call(number, KERN_SYSV_STAT_SLOT, (uintptr_t)slot, (uintptr_t)kern_ds, 0, 0, 0);
	if (result < 0)
		return -1;

	/* Succeeded: reports the identifier of the object in the slot. */
	return (int)result;
}

/* Makes one system call and reports its result, with errno set on failure. */
static intptr_t
sysv_call(
	uint32_t number,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c,
	uintptr_t d,
	uintptr_t e,
	uintptr_t f)
{
	intptr_t raw;
	intptr_t result;

	/* Makes the system call. */
	raw = __syscall6(number, a, b, c, d, e, f);

	/* Turns a failure into -1 with errno set. */
	result = syscall_result(raw);

	/* Reports the converted result. */
	return result;
}

/* Gives a pending thread cancellation its chance to act, when threads are in use. */
static void
sysv_cancel_point(
	void)
{
	/* Skips the point in a program that does not use threads. */
	if (__pthread_cancel_point == NULL)
		return;

	/* Acts on a pending cancel when cancellation is enabled for the thread. */
	__pthread_cancel_point();
}

/*
 * Tells the kernel whether a wait in msgsnd or msgrcv may be ended by a
 * thread cancel, which depends on whether cancellation is enabled.
 */
static uint32_t
sysv_message_control(
	void)
{
	int enabled;

	/* A program without the thread library has nothing to cancel. */
	if (__pthread_cancel_enabled == NULL)
		return 0;

	/* Asks whether the calling thread may be cancelled now. */
	enabled = __pthread_cancel_enabled();
	if (enabled == 0)
		return 0;

	/* Reports that the wait is a cancellation point for this thread. */
	return KERN_SYSV_MSG_CANCELABLE;
}

/* Finds the system call that serves a facility of the table walk. */
static int
sysv_facility_number(
	int facility,
	uint32_t *number)
{
	/* Chooses the system call of the facility. */
	switch (facility) {
	case IPC_SLOT_MSG:
		*number = KERN_SYS_sysv_msg;
		break;
	case IPC_SLOT_SEM:
		*number = KERN_SYS_sysv_sem;
		break;
	case IPC_SLOT_SHM:
		*number = KERN_SYS_sysv_shm;
		break;
	default:
		errno = EINVAL;
		return -1;
	}

	/* Succeeded: the number names the facility's system call. */
	return 0;
}

/*
 * Runs the control call of a message queue or a shared memory segment,
 * which differ only in the system call they use.
 */
static int
sysv_description_call(
	uint32_t number,
	int id,
	int command,
	void *kernel_ds)
{
	intptr_t result;

	/* Asks the kernel to run the command, passing the description's address or none. */
	result = sysv_call(number, KERN_SYSV_CTL, (uintptr_t)id, (uintptr_t)command, (uintptr_t)kernel_ds, 0, 0);
	if (result < 0)
		return -1;

	/* Succeeded: the command is done. */
	return 0;
}
