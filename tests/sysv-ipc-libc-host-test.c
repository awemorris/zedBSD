/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the C library's conversions between the public System V
 * descriptions and the kernel's fixed-width ones on the host.
 *
 * The system calls themselves are not run; only the functions that fill a
 * public structure from the kernel's, and the kernel's from the public one
 * for IPC_SET.  The expected values are written by hand from the field
 * lists of the descriptions.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin \
 *      -nostdinc -isystem include/libc -Iinclude -I. -Isrc/libc \
 *      -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
 *      src/libc/sysv-ipc-convert.c tests/sysv-ipc-libc-host-test.c \
 *      -o build/tmp/sysv-ipc-libc-host-test
 *   build/tmp/sysv-ipc-libc-host-test
 */

#include "sysv-ipc.h"
#include <stdio.h>
#include <string.h>

/* The public type's field widths the standard asks for. */
_Static_assert(sizeof(((struct semid_ds *)0)->sem_nsems) == sizeof(unsigned short), "sem_nsems is unsigned short");
_Static_assert(sizeof(((struct ipc_perm *)0)->gid) == sizeof(gid_t), "ipc_perm gid is gid_t");
_Static_assert(sizeof(((struct ipc_perm *)0)->cgid) == sizeof(gid_t), "ipc_perm cgid is gid_t");

/* How many checks ran and how many failed. */
static int total;
static int failed;

/* Forward declarations of the static functions. */
static void check_int(long long got, long long expected, const char *what);
static void fill_kern_perm(struct kern_sysv_perm *perm);
static void check_public_perm(const struct ipc_perm *perm, const char *what);
static void check_sem_from_kern(void);
static void check_msg_from_kern(void);
static void check_shm_from_kern(void);
static void check_to_kern(void);
static void check_edges(void);

/* Runs every check and reports the outcome as the last line. */
int
main(void)
{
	/* Runs the checks of each conversion. */
	check_sem_from_kern();
	check_msg_from_kern();
	check_shm_from_kern();
	check_to_kern();
	check_edges();

	/* The shared memory failure value is the address -1. */
	check_int(SHM_FAILED == (void *)-1, 1, "SHM_FAILED");

	/* Reports a failure as the last line. */
	if (failed != 0) {
		printf("sysv-ipc-libc-host-test: FAIL %d/%d\n", failed, total);
		return 1;
	}

	/* Succeeded: reports the number of checks. */
	printf("sysv-ipc-libc-host-test: PASS %d\n", total);
	return 0;
}

/* Counts one check of two integers and reports it when it fails. */
static void
check_int(
	long long got,
	long long expected,
	const char *what)
{
	total++;
	if (got != expected) {
		failed++;
		printf("FAIL: %s: got %lld, expected %lld\n", what, got, expected);
	}
}

/* Fills a kernel ownership with distinct values for every field. */
static void
fill_kern_perm(
	struct kern_sysv_perm *perm)
{
	memset(perm, 0, sizeof(*perm));
	perm->uid = 1001;
	perm->gid = 1002;
	perm->cuid = 1003;
	perm->cgid = 1004;
	perm->mode = 0640;
	perm->key = 0x1234;
	perm->seq = 0x12345;
}

/* Checks that the public ownership has what fill_kern_perm put in, with the sequence cut to 16 bits. */
static void
check_public_perm(
	const struct ipc_perm *perm,
	const char *what)
{
	check_int(perm->uid, 1001, what);
	check_int(perm->gid, 1002, what);
	check_int(perm->cuid, 1003, what);
	check_int(perm->cgid, 1004, what);
	check_int(perm->mode, 0640, what);
	check_int(perm->key, 0x1234, what);
	check_int(perm->seq, 0x2345, what);
}

/* Checks a semaphore set description from the kernel. */
static void
check_sem_from_kern(void)
{
	struct kern_semid_ds kern;
	struct semid_ds ds;

	/* Builds a kernel description with a distinct value in every field. */
	memset(&kern, 0, sizeof(kern));
	fill_kern_perm(&kern.perm);
	kern.otime = 10;
	kern.ctime = 20;
	kern.nsems = 3;
	/* Converts it into a public description that held garbage. */
	memset(&ds, 0xa5, sizeof(ds));
	__sysv_sem_from_kern(&ds, &kern);


	/* Compares every field with what was put in. */
	check_public_perm(&ds.sem_perm, "sem perm");
	check_int(ds.sem_otime, 10, "sem otime");
	check_int(ds.sem_ctime, 20, "sem ctime");
	check_int(ds.sem_nsems, 3, "sem nsems");
}

/* Checks a message queue description from the kernel. */
static void
check_msg_from_kern(void)
{
	struct kern_msqid_ds kern;
	struct msqid_ds ds;

	/* Builds a kernel description with a distinct value in every field. */
	memset(&kern, 0, sizeof(kern));
	fill_kern_perm(&kern.perm);
	kern.qnum = 2;
	kern.qbytes = 16384;
	kern.cbytes = 99;
	kern.lspid = 7;
	kern.lrpid = 8;
	kern.stime = 1;
	kern.rtime = 2;
	kern.ctime = 3;
	/* Converts it into a public description that held garbage. */
	memset(&ds, 0xa5, sizeof(ds));
	__sysv_msg_from_kern(&ds, &kern);


	/* Compares every field with what was put in. */
	check_public_perm(&ds.msg_perm, "msg perm");
	check_int(ds.msg_qnum, 2, "msg qnum");
	check_int(ds.msg_qbytes, 16384, "msg qbytes");
	check_int(ds.msg_lspid, 7, "msg lspid");
	check_int(ds.msg_lrpid, 8, "msg lrpid");
	check_int(ds.msg_stime, 1, "msg stime");
	check_int(ds.msg_rtime, 2, "msg rtime");
	check_int(ds.msg_ctime, 3, "msg ctime");
}

/* Checks a shared memory segment description from the kernel. */
static void
check_shm_from_kern(void)
{
	struct kern_shmid_ds kern;
	struct shmid_ds ds;

	/* Builds a kernel description with a distinct value in every field. */
	memset(&kern, 0, sizeof(kern));
	fill_kern_perm(&kern.perm);
	kern.segsz = 5000;
	kern.nattch = 2;
	kern.lpid = 9;
	kern.cpid = 10;
	kern.atime = 4;
	kern.dtime = 5;
	kern.ctime = 6;
	/* Converts it into a public description that held garbage. */
	memset(&ds, 0xa5, sizeof(ds));
	__sysv_shm_from_kern(&ds, &kern);


	/* Compares every field with what was put in. */
	check_public_perm(&ds.shm_perm, "shm perm");
	check_int(ds.shm_segsz, 5000, "shm segsz is not rounded");
	check_int(ds.shm_nattch, 2, "shm nattch");
	check_int(ds.shm_lpid, 9, "shm lpid");
	check_int(ds.shm_cpid, 10, "shm cpid");
	check_int(ds.shm_atime, 4, "shm atime");
	check_int(ds.shm_dtime, 5, "shm dtime");
	check_int(ds.shm_ctime, 6, "shm ctime");
}

/* Checks the direction of an IPC_SET: owner, group and mode go, the rest is zero. */
static void
check_to_kern(void)
{
	struct semid_ds sem;
	struct msqid_ds msg;
	struct shmid_ds shm;
	struct kern_semid_ds kern_sem;
	struct kern_msqid_ds kern_msg;
	struct kern_shmid_ds kern_shm;

	/* The semaphore set: the mode passes whole, since the kernel cuts it to nine bits. */
	memset(&sem, 0, sizeof(sem));
	sem.sem_perm.uid = 5;
	sem.sem_perm.gid = 6;
	sem.sem_perm.cuid = 7;
	sem.sem_perm.cgid = 8;
	sem.sem_perm.mode = 01777;
	sem.sem_perm.key = 9;
	sem.sem_perm.seq = 10;
	sem.sem_nsems = 4;
	memset(&kern_sem, 0xa5, sizeof(kern_sem));
	__sysv_sem_to_kern(&kern_sem, &sem);
	check_int(kern_sem.perm.uid, 5, "set uid");
	check_int(kern_sem.perm.gid, 6, "set gid");
	check_int(kern_sem.perm.mode, 01777, "set mode is not cut by the library");
	check_int(kern_sem.perm.cuid, 0, "set cuid is left zero");
	check_int(kern_sem.perm.cgid, 0, "set cgid is left zero");
	check_int(kern_sem.perm.key, 0, "set key is left zero");
	check_int(kern_sem.perm.seq, 0, "set seq is left zero");
	check_int(kern_sem.nsems, 0, "set nsems is left zero");

	/* The queue: the byte limit goes with the owner and the mode. */
	memset(&msg, 0, sizeof(msg));
	msg.msg_perm.uid = 11;
	msg.msg_perm.gid = 12;
	msg.msg_perm.mode = 0600;
	msg.msg_qbytes = 64;
	msg.msg_qnum = 3;
	memset(&kern_msg, 0xa5, sizeof(kern_msg));
	__sysv_msg_to_kern(&kern_msg, &msg);
	check_int(kern_msg.perm.uid, 11, "msg set uid");
	check_int(kern_msg.perm.gid, 12, "msg set gid");
	check_int(kern_msg.perm.mode, 0600, "msg set mode");
	check_int(kern_msg.qbytes, 64, "msg set qbytes");
	check_int(kern_msg.qnum, 0, "msg set qnum is left zero");

	/* The segment: only the owner and the mode go. */
	memset(&shm, 0, sizeof(shm));
	shm.shm_perm.uid = 13;
	shm.shm_perm.gid = 14;
	shm.shm_perm.mode = 0660;
	shm.shm_segsz = 4096;
	memset(&kern_shm, 0xa5, sizeof(kern_shm));
	__sysv_shm_to_kern(&kern_shm, &shm);
	check_int(kern_shm.perm.uid, 13, "shm set uid");
	check_int(kern_shm.perm.gid, 14, "shm set gid");
	check_int(kern_shm.perm.mode, 0660, "shm set mode");
	check_int(kern_shm.segsz, 0, "shm set segsz is left zero");
}

/* Checks values at the ends of their ranges: the largest owner and a negative key. */
static void
check_edges(void)
{
	struct kern_sysv_perm kern;
	struct ipc_perm perm;

	/* Uses the largest owner values and a negative key. */
	memset(&kern, 0, sizeof(kern));
	kern.uid = 0xfffffffeU;
	kern.gid = 0xffffffffU;
	kern.key = -1;
	kern.seq = 0x10000;
	__sysv_perm_from_kern(&perm, &kern);
	check_int(perm.uid, 0xfffffffeLL, "largest uid");
	check_int(perm.gid, 0xffffffffLL, "largest gid is not made negative");
	check_int(perm.key, -1, "negative key");
	check_int(perm.seq, 0, "generation 0x10000 wraps to 0");
}
