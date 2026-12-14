/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * System V shared memory, which the kernel keeps.
 */

#ifndef LIBC_SYS_SHM_H
#define LIBC_SYS_SHM_H

#ifdef __cplusplus
extern "C" {
#endif

#include <sys/ipc.h>
#include <time.h>

#define SHM_RDONLY 010000
#define SHM_RND    020000
#define SHMLBA 4096

/* What shmat returns when it fails. */
#define SHM_FAILED ((void *)-1)

/* The count of attachments of a shared memory segment. */
typedef unsigned long shmatt_t;

struct shmid_ds {
	struct ipc_perm shm_perm;
	size_t shm_segsz;
	pid_t shm_lpid, shm_cpid;
	shmatt_t shm_nattch;
	time_t shm_atime, shm_dtime, shm_ctime;
};

int shmget(key_t,size_t,int);
void *shmat(int,const void *,int);
int shmdt(const void *);
int shmctl(int,int,struct shmid_ds *);

#ifdef __cplusplus
}
#endif

#endif
