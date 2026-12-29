/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's process separation: the users its processes run as, the change
 * of user, the descriptors each process keeps, and the parent of the network
 * workers.
 *
 * The store asks for a job by sending the parent of the workers, over their
 * channel, one datagram of 8 bytes (the job's serial and its time limit in
 * seconds, both little endian) with one socket.  The parent forks a worker
 * that keeps that socket and nothing else, and kills a worker that runs past
 * its limit.
 *
 * The store also holds the write end of a pipe nobody writes to, and no other
 * process keeps that end.  The parent reads the other end, whose end of file
 * tells it that the store is gone, whatever way it went: the channel is a
 * datagram socket, and not every system reports that its peer closed.  The
 * starting process holds the only write end of a second such pipe whose read
 * end both the store and the parent watch, so neither remains if the starting
 * process ends unexpectedly.
 */

#ifndef ACCOUNTD_PRIVSEP_H
#define ACCOUNTD_PRIVSEP_H

#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The names and the numbers of the two users and their groups. */
#define AC_STORE_USER	"_account"
#define AC_STORE_ID	82L
#define AC_NET_USER	"_accountnet"
#define AC_NET_ID	83L

/* The most workers that run at once. */
#define AC_JOBS_MAX	8U

/*
 * The users the store and the network processes run as.  drop is 0 when the
 * daemon was not started by root, and every process then keeps its user.
 */
struct ac_ids { uid_t store_uid; gid_t store_gid; uid_t net_uid; gid_t net_gid; int drop; };

int ac_ids_choose(struct ac_ids *ids);			/* 0, or EEXIST when another user has the number */
/* The rule alone, for users and groups: by_name is the number the name has (-1: no such name), holder the name that has our number (NULL: none). */
int ac_ids_pick(long number, long by_name, const char *holder, const char *name, long *chosen);
void ac_drop(uid_t uid, gid_t gid);			/* ends the process when it cannot, or when root can be had again */
void ac_keep_only(int *descriptors, unsigned count);	/* moves them to 3, 4, ...; 0 to 2 are /dev/null; the others are closed */
void ac_keep_with_standard(int *descriptors, unsigned count);	/* as ac_keep_only, but 0 to 2 stay */
int ac_job_send(int channel, uint32_t serial, uint32_t seconds, int job);	/* 0 or errno; does not wait */
void ac_net_run(int channel);				/* the parent of the workers; ends when the channel does */
void ac_net_run_with_store(int channel, int life, int parent_life);	/* as ac_net_run, and ends when the store's or starting process's pipe does (-1: none) */

#ifdef __cplusplus
}
#endif

#endif
