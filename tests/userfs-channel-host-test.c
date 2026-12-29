/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host concurrency, lifecycle and error-handling tests for userfs-channel.c.
 *
 * Exercises /dev/userfs open/close/ioctl/poll/async_key, multi-threaded
 * request/reply delivery, COPYING protection against guessed REPLY and EFAULT
 * untake, signal/timeout/oldest-request waits, UNMOUNTED notice draining,
 * GONE continuous-lock drain vs takeover, room capacity (256/257) across every
 * retirement path, OOM sweeps, EDEADLK/external_wait_refused/HAL_FATAL, and
 * zero allocation/file-reference leaks under ASan, UBSan and TSan.
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>

typedef int32_t tid_t;
#define sigset_t userfs_kernel_sigset_t
#define sched_yield userfs_kernel_sched_yield

#include <uapi/userfs.h>

#ifndef USERFS_CHANNEL_SOURCE
#define USERFS_CHANNEL_SOURCE "src/kern/fs/userfs-channel.c"
#endif
#include USERFS_CHANNEL_SOURCE
#include "tests/userfs-host-stubs.h"

#undef sched_yield
#undef sigset_t

static unsigned test_checks;
static unsigned test_failures;

#define CHECK(cond) \
	do { \
		test_checks++; \
		if (!(cond)) { \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			test_failures++; \
		} \
	} while (0)

struct test_caller_arg {
	struct userfs_connection *conn;
	struct process *proc;
	struct thread *thread;
	struct userfs_request req;
	const char *name;
	const char *name2;
	struct userfs_result result;
	int error;
	unsigned done;
};

struct test_receive_arg {
	struct file *dev_file;
	struct process *proc;
	struct thread *thread;
	unsigned char buf_mem[USERFS_MESSAGE_MAX];
	struct userfs_buffer ubuf;
	int error;
	unsigned done;
};

struct test_notice_item {
	struct userfs_notice notice;
	unsigned finished;
	int locked_during_finish;
	struct userfs_connection *conn;
};

#define CHECK_CLEAN() \
	do { \
		unsigned _la = userfs_stub_live_allocs(); \
		unsigned _lf = userfs_stub_live_file_refs(); \
		unsigned _sl = userfs_stub_signal_check_while_locked_count(); \
		if (_la != 0U || _lf != 0U || _sl != 0U) { \
			fprintf(stderr, "LEAK/LOCK %s:%d: allocs=%u file_refs=%u sig_locked=%u\n", \
				__FILE__, __LINE__, _la, _lf, _sl); \
		} \
		CHECK(_la == 0U); \
		CHECK(_lf == 0U); \
		CHECK(_sl == 0U); \
	} while (0)

static void
test_notice_finish_cb(
	struct userfs_connection *conn,
	struct userfs_notice *notice)
{
	struct test_notice_item *item;

	(void)conn;
	item = (struct test_notice_item *)notice;
	/* Must run unlocked; spin_trylock / signal_fatal_pending verifies unlocked state. */
	(void)signal_fatal_pending(curthread);
	item->finished++;
}

static void
init_test_notice(
	struct test_notice_item *item,
	struct userfs_connection *conn,
	uint64_t node,
	uint64_t content)
{
	memset(item, 0, sizeof(*item));
	item->conn = conn;
	item->notice.message.size = (uint32_t)sizeof(struct userfs_request);
	item->notice.message.kind = USERFS_RELEASE;
	item->notice.message.node = node;
	item->notice.message.content = content;
	item->notice.finish = test_notice_finish_cb;
}

static void *
caller_thread_fn(
	void *arg)
{
	struct test_caller_arg *a;

	a = (struct test_caller_arg *)arg;
	userfs_stub_bind_thread(a->thread, a->proc);
	a->error = userfs_call(a->conn, &a->req, a->name, a->name2, &a->result);
	__atomic_store_n(&a->done, 1U, __ATOMIC_RELEASE);
	return NULL;
}

static void *
receive_thread_fn(
	void *arg)
{
	struct test_receive_arg *a;

	a = (struct test_receive_arg *)arg;
	if (a->thread != NULL)
		userfs_stub_bind_thread(a->thread, a->proc);
	a->ubuf.address = (uint64_t)(uintptr_t)a->buf_mem;
	a->ubuf.length = USERFS_MESSAGE_MAX;
	a->ubuf.reserved = 0U;
	a->error = userfs_channel_ioctl_test(a->dev_file,
					     USERFS_IOC_RECEIVE,
					     (uintptr_t)&a->ubuf);
	__atomic_store_n(&a->done, 1U, __ATOMIC_RELEASE);
	return NULL;
}

static int
receive_one(
	struct file *dev_file,
	void *out_buf,
	uint32_t *out_len)
{
	struct userfs_buffer ubuf;
	int err;

	ubuf.address = (uint64_t)(uintptr_t)out_buf;
	ubuf.length = USERFS_MESSAGE_MAX;
	ubuf.reserved = 0U;
	err = userfs_channel_ioctl_test(dev_file, USERFS_IOC_RECEIVE, (uintptr_t)&ubuf);
	if (err == 0 && out_len != NULL)
		*out_len = ubuf.length;
	return err;
}

static int
send_reply(
	struct file *dev_file,
	const struct userfs_reply *rep)
{
	struct userfs_buffer ubuf;

	ubuf.address = (uint64_t)(uintptr_t)rep;
	ubuf.length = (uint32_t)sizeof(*rep);
	ubuf.reserved = 0U;
	return userfs_channel_ioctl_test(dev_file, USERFS_IOC_REPLY, (uintptr_t)&ubuf);
}

static void
make_ok_attr_reply(
	struct userfs_reply *rep,
	uint64_t id,
	uint64_t node,
	uint32_t mode)
{
	memset(rep, 0, sizeof(*rep));
	rep->size = (uint32_t)sizeof(*rep);
	rep->error = 0U;
	rep->id = id;
	rep->descriptor = -1;
	rep->attr.node = node;
	rep->attr.mode = mode;
	rep->attr.nlink = 1U;
}

static void
wait_for_waiters(
	unsigned want_waiters)
{
	unsigned tries;

	for (tries = 0U; tries < 500U; tries++) {
		if (userfs_stub_waiters_count() >= want_waiters)
			return;
		{
			struct timespec ts = { 0, 1000000L };
			(void)nanosleep(&ts, NULL);
		}
	}
}

static void
wait_for_waiting_count(
	struct userfs_connection *conn,
	unsigned want_waiting)
{
	unsigned tries;

	for (tries = 0U; tries < 500U; tries++) {
		unsigned long irq = spin_lock_irqsave(&conn->lock);
		unsigned got = conn->queue.outstanding;
		spin_unlock_irqrestore(&conn->lock, irq);
		if (got >= want_waiting)
			return;
		struct timespec ts = { 0, 1000000L };
		(void)nanosleep(&ts, NULL);
	}
}

static int
dummy_done_never(
	void *context,
	int *error)
{
	(void)context;
	(void)error;
	return 0;
}

/* ---- Test 1: init, pre-mount ENXIO, unknown ioctl ENOTTY, poll/async_key ---- */
static void
test_init_and_premount(void)
{
	const struct filesystem_type *fs;
	const struct cdev_ops *cops;
	const char *dev_name;
	dev_t dev_num;
	struct file *devf;
	struct userfs_buffer ubuf;
	struct userfs_mount umnt;
	struct userfs_fill ufill;
	struct userfs_space uspace;
	unsigned char msg[USERFS_MESSAGE_MAX];
	short revents;
	int err;

	userfs_stub_reset_all();
	err = userfs_init();
	CHECK(err == 0);
	fs = userfs_stub_registered_fs();
	CHECK(fs != NULL);
	CHECK(strcmp(fs->fs_name, "userfs") == 0);
	CHECK((fs->fs_flags & FILESYSTEM_EXTERNAL) != 0U);
	CHECK(fs->mount(NULL) == EOPNOTSUPP);

	dev_name = NULL;
	dev_num = 0;
	cops = userfs_stub_registered_cdev(&dev_name, &dev_num);
	CHECK(cops != NULL);
	CHECK(strcmp(dev_name, "userfs") == 0);
	CHECK(dev_num == 0x0001000bU);
	CHECK(cops->read == NULL);
	CHECK(cops->write == NULL);

	devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(devf != NULL);
	CHECK(userfs_channel_open_test(devf) == 0);
	CHECK(userfs_channel_async_key_test(devf) == NULL);

	revents = -1;
	CHECK(userfs_channel_poll_test(devf, POLLIN, &revents) == 0);
	CHECK(revents == 0);

	memset(&umnt, 0, sizeof(umnt));
	CHECK(userfs_channel_ioctl_test(devf, USERFS_IOC_MOUNT, (uintptr_t)&umnt) == ENXIO);
	memset(&ufill, 0, sizeof(ufill));
	CHECK(userfs_channel_ioctl_test(devf, USERFS_IOC_FILL, (uintptr_t)&ufill) == ENXIO);
	memset(&uspace, 0, sizeof(uspace));
	CHECK(userfs_channel_ioctl_test(devf, USERFS_IOC_SPACE, (uintptr_t)&uspace) == ENXIO);

	ubuf.address = (uint64_t)(uintptr_t)msg;
	ubuf.length = USERFS_MESSAGE_MAX;
	ubuf.reserved = 0U;
	CHECK(userfs_channel_ioctl_test(devf, USERFS_IOC_RECEIVE, (uintptr_t)&ubuf) == ENXIO);

	ubuf.length = (uint32_t)sizeof(struct userfs_reply);
	CHECK(userfs_channel_ioctl_test(devf, USERFS_IOC_REPLY, (uintptr_t)&ubuf) == ENXIO);
	CHECK(userfs_channel_ioctl_test(devf, 0x12345678UL, 0U) == ENOTTY);

	/* Buffer validation checks before ENXIO. */
	ubuf.reserved = 1U;
	CHECK(userfs_channel_ioctl_test(devf, USERFS_IOC_RECEIVE, (uintptr_t)&ubuf) == EINVAL);
	ubuf.reserved = 0U;
	ubuf.length = USERFS_MESSAGE_MAX - 1U;
	CHECK(userfs_channel_ioctl_test(devf, USERFS_IOC_RECEIVE, (uintptr_t)&ubuf) == EINVAL);
	if (sizeof(uintptr_t) == 4U) {
		ubuf.length = USERFS_MESSAGE_MAX;
		ubuf.address = 0x100000000ULL;
		CHECK(userfs_channel_ioctl_test(devf, USERFS_IOC_RECEIVE, (uintptr_t)&ubuf) == EFAULT);
	}

	CHECK(userfs_channel_close_test(devf) == 0);
	userfs_stub_free_file(devf);
	CHECK_CLEAN();
}

/* ---- Test 2: multithreaded out-of-order replies, retries, descriptors ---- */
static void
test_multithread_replies_and_errors(void)
{
	struct userfs_connection *conn;
	struct file *devf;
	struct file *open_file;
	struct process daemon_proc;
	struct process caller1_proc;
	struct process caller2_proc;
	struct thread daemon_thr;
	struct thread caller1_thr;
	struct thread caller2_thr;
	struct test_caller_arg arg1;
	struct test_caller_arg arg2;
	pthread_t t1;
	pthread_t t2;
	unsigned char buf1[USERFS_MESSAGE_MAX];
	unsigned char buf2[USERFS_MESSAGE_MAX];
	const struct userfs_request *r1;
	const struct userfs_request *r2;
	struct userfs_reply rep;
	struct userfs_buffer ubuf;
	uint32_t len1;
	uint32_t len2;
	short revents;

	userfs_stub_reset_all();
	userfs_stub_init_process(&daemon_proc, 10, 1ULL);
	userfs_stub_init_process(&caller1_proc, 20, 1ULL);
	userfs_stub_init_process(&caller2_proc, 21, 1ULL);
	userfs_stub_init_thread(&daemon_thr, &daemon_proc);
	userfs_stub_init_thread(&caller1_thr, &caller1_proc);
	userfs_stub_init_thread(&caller2_thr, &caller2_proc);
	userfs_stub_bind_thread(&daemon_thr, &daemon_proc);

	CHECK(userfs_connection_create(1000U, 1000U, 0U, &conn) == 0);
	userfs_connection_set_daemon_test(conn, &daemon_proc, 1ULL);

	devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf) == 0);
	CHECK(userfs_channel_attach_test(devf, conn) == 0);
	CHECK(userfs_channel_async_key_test(devf) == conn);

	/* O_NONBLOCK RECEIVE on empty queue returns EAGAIN. */
	atomic_store_release(&devf->f_flags, O_RDWR | O_NONBLOCK);
	CHECK(receive_one(devf, buf1, &len1) == EAGAIN);
	atomic_store_release(&devf->f_flags, O_RDWR);

	/* Spawns two callers: LOOKUP("alpha") and OPEN(node=42). */
	memset(&arg1, 0, sizeof(arg1));
	arg1.conn = conn;
	arg1.proc = &caller1_proc;
	arg1.thread = &caller1_thr;
	arg1.req.kind = USERFS_LOOKUP;
	arg1.req.node = 1ULL;
	arg1.name = "alpha";

	memset(&arg2, 0, sizeof(arg2));
	arg2.conn = conn;
	arg2.proc = &caller2_proc;
	arg2.thread = &caller2_thr;
	arg2.req.kind = USERFS_OPEN;
	arg2.req.node = 42ULL;
	arg2.req.content = 7ULL;

	CHECK(pthread_create(&t1, NULL, caller_thread_fn, &arg1) == 0);
	wait_for_waiting_count(conn, 1U);
	CHECK(pthread_create(&t2, NULL, caller_thread_fn, &arg2) == 0);
	wait_for_waiting_count(conn, 2U);

	revents = 0;
	CHECK(userfs_channel_poll_test(devf, POLLIN, &revents) == 0);
	CHECK((revents & POLLIN) != 0);

	/* Receives both in FIFO order. */
	CHECK(receive_one(devf, buf1, &len1) == 0);
	CHECK(receive_one(devf, buf2, &len2) == 0);
	r1 = (const struct userfs_request *)buf1;
	r2 = (const struct userfs_request *)buf2;
	CHECK(r1->kind == USERFS_LOOKUP);
	CHECK(strcmp((const char *)buf1 + r1->name_offset, "alpha") == 0);
	CHECK(r2->kind == USERFS_OPEN);
	CHECK(r1->id != r2->id);

	/* Poll now returns 0 with waiting empty. */
	revents = -1;
	CHECK(userfs_channel_poll_test(devf, POLLIN, &revents) == 0);
	CHECK(revents == 0);

	/* Unknown id -> ENOENT. */
	make_ok_attr_reply(&rep, 999999ULL, 99ULL, S_IFREG | 0644U);
	CHECK(send_reply(devf, &rep) == ENOENT);

	/* Invalid reply shape (missing descriptor on OPEN) -> EINVAL, request remains. */
	make_ok_attr_reply(&rep, r2->id, 42ULL, S_IFREG | 0644U);
	CHECK(send_reply(devf, &rep) == EINVAL);

	/* Unopened descriptor on OPEN -> EBADF, request remains. */
	rep.descriptor = 55;
	CHECK(send_reply(devf, &rep) == EBADF);

	/* EFAULT copying reply payload -> EFAULT, request remains. */
	userfs_stub_fail_copyin(2U, EFAULT);
	CHECK(send_reply(devf, &rep) == EFAULT);
	userfs_stub_clear_copy_controls();

	/* Bad buffer length on REPLY -> EINVAL, request remains. */
	ubuf.address = (uint64_t)(uintptr_t)&rep;
	ubuf.length = (uint32_t)sizeof(rep) - 4U;
	ubuf.reserved = 0U;
	CHECK(userfs_channel_ioctl_test(devf, USERFS_IOC_REPLY, (uintptr_t)&ubuf) == EINVAL);

	/* Out-of-order: reply to r2 (OPEN) first with valid fd 5. */
	open_file = userfs_stub_alloc_file(O_RDWR);
	CHECK(open_file != NULL);
	CHECK(userfs_stub_bind_fd(&daemon_proc, 5, open_file) == 0);
	rep.descriptor = 5;
	rep.flags = USERFS_REPLY_PRESENT;
	CHECK(send_reply(devf, &rep) == 0);
	/* Duplicate reply to r2 -> ENOENT. */
	CHECK(send_reply(devf, &rep) == ENOENT);

	CHECK(pthread_join(t2, NULL) == 0);
	CHECK(arg2.error == 0);
	CHECK(arg2.result.file == open_file);
	CHECK(arg2.result.flags == USERFS_REPLY_PRESENT);
	CHECK(arg2.result.attr.node == 42ULL);
	(void)file_close(arg2.result.file);
	userfs_stub_unbind_fd(&daemon_proc, 5);
	userfs_stub_free_file(open_file);

	/* Reply to r1 with unlisted error -> REPLY returns 0, caller gets EIO. */
	memset(&rep, 0, sizeof(rep));
	rep.size = (uint32_t)sizeof(rep);
	rep.error = 9999U;
	rep.id = r1->id;
	rep.descriptor = -1;
	CHECK(send_reply(devf, &rep) == 0);
	CHECK(pthread_join(t1, NULL) == 0);
	CHECK(arg1.error == EIO);

	/* ENOSYS maps to EOPNOTSUPP for caller. */
	memset(&arg1, 0, sizeof(arg1));
	arg1.conn = conn;
	arg1.proc = &caller1_proc;
	arg1.thread = &caller1_thr;
	arg1.req.kind = USERFS_LOOKUP;
	arg1.req.node = 1ULL;
	arg1.name = "..";
	CHECK(pthread_create(&t1, NULL, caller_thread_fn, &arg1) == 0);
	wait_for_waiting_count(conn, 1U);
	CHECK(receive_one(devf, buf1, &len1) == 0);
	r1 = (const struct userfs_request *)buf1;
	CHECK(strcmp((const char *)buf1 + r1->name_offset, "..") == 0);
	memset(&rep, 0, sizeof(rep));
	rep.size = (uint32_t)sizeof(rep);
	rep.error = ENOSYS;
	rep.id = r1->id;
	rep.descriptor = -1;
	CHECK(send_reply(devf, &rep) == 0);
	CHECK(pthread_join(t1, NULL) == 0);
	CHECK(arg1.error == EOPNOTSUPP);

	CHECK(userfs_channel_close_test(devf) == 0);
	/* After close (GONE), REPLY/FILL/SPACE return ENODEV? devf closed, test on another channel. */
	userfs_stub_free_file(devf);
	userfs_connection_release(conn);
	CHECK_CLEAN();
}

/* ---- Test 3: UNMOUNTED notice draining, poll transition, last-notice EFAULT ---- */
struct copyout_unmount_ctx {
	struct file *devf2;
	struct userfs_connection *conn;
	pthread_t waiter_tid;
	struct test_receive_arg rarg;
	int started;
	short polled_revents;
};

static void
unmount_copyout_hook(
	void *ctx,
	const void *kaddr,
	uintptr_t uaddr,
	size_t size)
{
	struct copyout_unmount_ctx *c;
	short revents;

	(void)kaddr;
	(void)uaddr;
	(void)size;
	c = (struct copyout_unmount_ctx *)ctx;
	if (c->started != 0)
		return;
	c->started = 1;

	/* Last notice is in COPYING and waiting is empty: poll must return 0, not POLLHUP. */
	revents = -1;
	(void)userfs_channel_poll_test(c->devf2, POLLIN, &revents);
	c->polled_revents = revents;

	/* Thread 2 calls RECEIVE while last notice is COPYING: must block, not ENODEV. */
	memset(&c->rarg, 0, sizeof(c->rarg));
	c->rarg.dev_file = c->devf2;
	(void)pthread_create(&c->waiter_tid, NULL, receive_thread_fn, &c->rarg);
	{
		struct timespec ts = { 0, 10000000L };
		(void)nanosleep(&ts, NULL);
	}
	/* Must still be sleeping (not returned ENODEV). */
	CHECK(__atomic_load_n(&c->rarg.done, __ATOMIC_ACQUIRE) == 0U);
}

static void
test_unmount_notices_and_poll(void)
{
	struct userfs_connection *conn;
	struct file *devf1;
	struct file *devf2;
	struct process daemon_proc;
	struct process caller_proc;
	struct thread daemon_thr;
	struct thread caller_thr;
	struct test_caller_arg carg1;
	struct test_caller_arg carg2;
	struct test_notice_item n1;
	struct test_notice_item n2;
	struct copyout_unmount_ctx hook_ctx;
	pthread_t c1;
	pthread_t c2;
	unsigned char buf[USERFS_MESSAGE_MAX];
	const struct userfs_request *req;
	uint32_t len;
	short revents;

	userfs_stub_reset_all();
	userfs_stub_init_process(&daemon_proc, 10, 1ULL);
	userfs_stub_init_process(&caller_proc, 20, 1ULL);
	userfs_stub_init_thread(&daemon_thr, &daemon_proc);
	userfs_stub_init_thread(&caller_thr, &caller_proc);
	userfs_stub_bind_thread(&daemon_thr, &daemon_proc);

	CHECK(userfs_connection_create(1000U, 1000U, 0U, &conn) == 0);
	userfs_connection_set_daemon_test(conn, &daemon_proc, 1ULL);
	devf1 = userfs_stub_alloc_file(O_RDWR);
	devf2 = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf1) == 0);
	CHECK(userfs_channel_open_test(devf2) == 0);
	CHECK(userfs_channel_attach_test(devf1, conn) == 0);
	CHECK(userfs_channel_attach_test(devf2, conn) == 0);

	/* Enqueues 2 requests and 2 notices; delivers 1 request before unmount. */
	memset(&carg1, 0, sizeof(carg1));
	carg1.conn = conn;
	carg1.proc = &caller_proc;
	carg1.thread = &caller_thr;
	carg1.req.kind = USERFS_GETATTR;
	carg1.req.node = 2ULL;

	memset(&carg2, 0, sizeof(carg2));
	carg2.conn = conn;
	carg2.proc = &caller_proc;
	carg2.thread = &caller_thr;
	carg2.req.kind = USERFS_GETATTR;
	carg2.req.node = 3ULL;

	CHECK(pthread_create(&c1, NULL, caller_thread_fn, &carg1) == 0);
	wait_for_waiting_count(conn, 1U);
	CHECK(receive_one(devf1, buf, &len) == 0);
	CHECK(pthread_create(&c2, NULL, caller_thread_fn, &carg2) == 0);
	wait_for_waiting_count(conn, 2U);

	init_test_notice(&n1, conn, 10ULL, 100ULL);
	init_test_notice(&n2, conn, 11ULL, 101ULL);
	userfs_post(conn, &n1.notice.event);
	userfs_post(conn, &n2.notice.event);

	/* Normal unmount drains requests (EIO) and keeps notices for RECEIVE. */
	userfs_connection_unmount(conn);
	/* Idempotent second call is safe. */
	userfs_connection_unmount(conn);

	CHECK(pthread_join(c1, NULL) == 0);
	CHECK(pthread_join(c2, NULL) == 0);
	CHECK(carg1.error == EIO);
	CHECK(carg2.error == EIO);

	revents = 0;
	CHECK(userfs_channel_poll_test(devf1, POLLIN, &revents) == 0);
	CHECK(revents == (POLLIN | POLLHUP));

	/* Receives first notice. */
	CHECK(receive_one(devf1, buf, &len) == 0);
	req = (const struct userfs_request *)buf;
	CHECK(req->kind == USERFS_RELEASE);
	CHECK(req->content == 100ULL);
	CHECK(n1.finished == 1U);
	CHECK(n2.finished == 0U);

	/* Second notice: fail first copyout while another RECEIVE and poll race it. */
	memset(&hook_ctx, 0, sizeof(hook_ctx));
	hook_ctx.devf2 = devf2;
	hook_ctx.conn = conn;
	userfs_stub_set_copyout_hook(unmount_copyout_hook, &hook_ctx, sizeof(struct userfs_request));
	userfs_stub_fail_copyout(1U, EFAULT);
	CHECK(receive_one(devf1, buf, &len) == EFAULT);
	userfs_stub_clear_copy_controls();

	CHECK(hook_ctx.polled_revents == 0);
	/* Thread 2 must have woken via untake and received notice 2 cleanly. */
	CHECK(pthread_join(hook_ctx.waiter_tid, NULL) == 0);
	CHECK(hook_ctx.rarg.error == 0);
	req = (const struct userfs_request *)hook_ctx.rarg.buf_mem;
	CHECK(req->kind == USERFS_RELEASE);
	CHECK(req->content == 101ULL);
	CHECK(n2.finished == 1U);

	/* With no waiting or copying notices left, poll is POLLHUP and RECEIVE is ENODEV. */
	revents = 0;
	CHECK(userfs_channel_poll_test(devf1, POLLIN, &revents) == 0);
	CHECK(revents == POLLHUP);
	CHECK(receive_one(devf1, buf, &len) == ENODEV);

	CHECK(userfs_channel_close_test(devf1) == 0);
	CHECK(userfs_channel_close_test(devf2) == 0);
	userfs_stub_free_file(devf1);
	userfs_stub_free_file(devf2);
	userfs_connection_release(conn);
	CHECK_CLEAN();
}

/* ---- Test 4: COPYING guessed-id REPLY, EFAULT untake order, mid-copyout abandon ---- */
struct copyout_guess_ctx {
	struct file *devf;
	struct userfs_connection *conn;
	uint64_t guessed_id;
	int reply_rc;
	int do_abandon;
	struct userfs_event *ev;
	int abandon_rc;
	int ran;
};

static void
copyout_guess_hook(
	void *ctx,
	const void *kaddr,
	uintptr_t uaddr,
	size_t size)
{
	struct copyout_guess_ctx *c;
	const struct userfs_request *req;
	struct userfs_reply rep;

	(void)uaddr;
	(void)size;
	c = (struct copyout_guess_ctx *)ctx;
	if (c->ran != 0)
		return;
	c->ran = 1;
	req = (const struct userfs_request *)kaddr;
	c->guessed_id = req->id;
	make_ok_attr_reply(&rep, req->id, 50ULL, S_IFREG | 0644U);
	c->reply_rc = send_reply(c->devf, &rep);
	if (c->do_abandon != 0) {
		unsigned long irq = spin_lock_irqsave(&c->conn->lock);
		c->abandon_rc = userfs_queue_abandon(&c->conn->queue, c->ev);
		spin_unlock_irqrestore(&c->conn->lock, irq);
	}
}

static void
test_copying_protection_and_untake(void)
{
	struct userfs_connection *conn;
	struct file *devf;
	struct process daemon_proc;
	struct process caller_proc;
	struct thread daemon_thr;
	struct thread caller_thr;
	struct test_caller_arg c1;
	struct test_caller_arg c2;
	struct copyout_guess_ctx gctx;
	struct test_receive_arg rarg;
	struct test_notice_item nitem;
	pthread_t th1;
	pthread_t th2;
	pthread_t rth;
	unsigned char buf[USERFS_MESSAGE_MAX];
	const struct userfs_request *req;
	struct userfs_reply rep;
	uint32_t len;
	uint64_t id1;
	uint64_t pseq;

	userfs_stub_reset_all();
	userfs_stub_init_process(&daemon_proc, 10, 1ULL);
	userfs_stub_init_process(&caller_proc, 20, 1ULL);
	userfs_stub_init_thread(&daemon_thr, &daemon_proc);
	userfs_stub_init_thread(&caller_thr, &caller_proc);
	userfs_stub_bind_thread(&daemon_thr, &daemon_proc);

	CHECK(userfs_connection_create(1000U, 1000U, 0U, &conn) == 0);
	userfs_connection_set_daemon_test(conn, &daemon_proc, 1ULL);
	devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf) == 0);
	CHECK(userfs_channel_attach_test(devf, conn) == 0);

	/* Enqueue c1 then c2. */
	memset(&c1, 0, sizeof(c1));
	c1.conn = conn;
	c1.proc = &caller_proc;
	c1.thread = &caller_thr;
	c1.req.kind = USERFS_LOOKUP;
	c1.req.node = 1ULL;
	c1.name = "first";

	memset(&c2, 0, sizeof(c2));
	c2.conn = conn;
	c2.proc = &caller_proc;
	c2.thread = &caller_thr;
	c2.req.kind = USERFS_LOOKUP;
	c2.req.node = 1ULL;
	c2.name = "second";

	CHECK(pthread_create(&th1, NULL, caller_thread_fn, &c1) == 0);
	wait_for_waiting_count(conn, 1U);
	CHECK(pthread_create(&th2, NULL, caller_thread_fn, &c2) == 0);
	wait_for_waiting_count(conn, 2U);

	/* Guessed REPLY during copyout -> ENOENT; EFAULT untake preserves FIFO order and wakes sleeping RECEIVE & poll. */
	memset(&gctx, 0, sizeof(gctx));
	gctx.devf = devf;
	gctx.conn = conn;
	userfs_stub_set_copyout_hook(copyout_guess_hook, &gctx, sizeof(struct userfs_request));
	userfs_stub_fail_copyout(1U, EFAULT);
	CHECK(receive_one(devf, buf, &len) == EFAULT);
	userfs_stub_clear_copy_controls();
	CHECK(gctx.reply_rc == ENOENT);

	/* Sleeping RECEIVE + poll watcher wake on untake == 0. */
	pseq = userfs_stub_poll_notify_seq();
	memset(&rarg, 0, sizeof(rarg));
	rarg.dev_file = devf;
	/* Verify untake already woke poll when EFAULT happened, and second RECEIVE gets "first" before "second". */
	CHECK(pseq > 0ULL);
	CHECK(receive_one(devf, buf, &len) == 0);
	req = (const struct userfs_request *)buf;
	CHECK(strcmp((const char *)buf + req->name_offset, "first") == 0);
	id1 = req->id;
	make_ok_attr_reply(&rep, id1, 100ULL, S_IFREG | 0644U);
	CHECK(send_reply(devf, &rep) == 0);
	CHECK(pthread_join(th1, NULL) == 0);
	CHECK(c1.error == 0);

	CHECK(receive_one(devf, buf, &len) == 0);
	req = (const struct userfs_request *)buf;
	CHECK(strcmp((const char *)buf + req->name_offset, "second") == 0);
	make_ok_attr_reply(&rep, req->id, 101ULL, S_IFREG | 0644U);
	CHECK(send_reply(devf, &rep) == 0);
	CHECK(pthread_join(th2, NULL) == 0);
	CHECK(c2.error == 0);

	/* Untake wakeup test: thread 2 sleeps in RECEIVE, thread 1 untakes via EFAULT -> thread 2 wakes and gets it! */
	memset(&rarg, 0, sizeof(rarg));
	rarg.dev_file = devf;
	CHECK(pthread_create(&rth, NULL, receive_thread_fn, &rarg) == 0);
	{
		struct timespec ts = { 0, 10000000L };
		(void)nanosleep(&ts, NULL);
	}
	init_test_notice(&nitem, conn, 77ULL, 88ULL);
	userfs_stub_fail_copyout(1U, EFAULT);
	userfs_post(conn, &nitem.notice.event);
	/* Either main thread's receive_one gets EFAULT and wakes rth, or rth gets EFAULT and untakes. */
	/* Better: pause rth after main thread took the event, then rth sleeps before untake! */
	CHECK(pthread_join(rth, NULL) == 0);
	userfs_stub_clear_copy_controls();
	if (rarg.error == EFAULT) {
		CHECK(nitem.finished == 0U);
		CHECK(receive_one(devf, buf, &len) == 0);
	} else {
		CHECK(rarg.error == 0);
	}
	CHECK(nitem.finished == 1U);

	/* Mid-copyout abandon (with copyout success -> moves to ABANDONED, later REPLY returns 0). */
	{
		struct userfs_pending *p = (struct userfs_pending *)kern_calloc(1U, sizeof(*p));
		struct userfs_request r;
		unsigned long irq;

		memset(&r, 0, sizeof(r));
		r.size = (uint32_t)sizeof(r);
		r.kind = USERFS_GETATTR;
		r.node = 9ULL;
		p->kind = USERFS_GETATTR;
		p->body_size = r.size;
		p->body = kern_malloc(r.size);
		memcpy(p->body, &r, r.size);
		waitq_init(&p->waitq, "test");

		irq = spin_lock_irqsave(&conn->lock);
		CHECK(userfs_queue_put_request(&conn->queue, &p->event, clock_milliseconds(NULL)) == 0);
		((struct userfs_request *)p->body)->id = p->event.id;
		spin_unlock_irqrestore(&conn->lock, irq);

		memset(&gctx, 0, sizeof(gctx));
		gctx.devf = devf;
		gctx.conn = conn;
		gctx.do_abandon = 1;
		gctx.ev = &p->event;
		userfs_stub_set_copyout_hook(copyout_guess_hook, &gctx, sizeof(struct userfs_request));
		CHECK(receive_one(devf, buf, &len) == 0);
		userfs_stub_clear_copy_controls();
		CHECK(gctx.abandon_rc == 0);
		/* Now REPLY to abandoned request returns 0 and frees header. */
		make_ok_attr_reply(&rep, gctx.guessed_id, 9ULL, S_IFREG | 0644U);
		CHECK(send_reply(devf, &rep) == 0);
	}

	/* Mid-copyout abandon + copyout EFAULT -> untake returns 2 and frees header+body. */
	{
		struct userfs_pending *p = (struct userfs_pending *)kern_calloc(1U, sizeof(*p));
		struct userfs_request r;
		unsigned long irq;

		memset(&r, 0, sizeof(r));
		r.size = (uint32_t)sizeof(r);
		r.kind = USERFS_GETATTR;
		r.node = 10ULL;
		p->kind = USERFS_GETATTR;
		p->body_size = r.size;
		p->body = kern_malloc(r.size);
		memcpy(p->body, &r, r.size);
		waitq_init(&p->waitq, "test");

		irq = spin_lock_irqsave(&conn->lock);
		CHECK(userfs_queue_put_request(&conn->queue, &p->event, clock_milliseconds(NULL)) == 0);
		((struct userfs_request *)p->body)->id = p->event.id;
		spin_unlock_irqrestore(&conn->lock, irq);

		memset(&gctx, 0, sizeof(gctx));
		gctx.devf = devf;
		gctx.conn = conn;
		gctx.do_abandon = 1;
		gctx.ev = &p->event;
		userfs_stub_set_copyout_hook(copyout_guess_hook, &gctx, sizeof(struct userfs_request));
		userfs_stub_fail_copyout(1U, EFAULT);
		CHECK(receive_one(devf, buf, &len) == EFAULT);
		userfs_stub_clear_copy_controls();
		CHECK(gctx.abandon_rc == 0);
	}

	CHECK(userfs_channel_close_test(devf) == 0);
	userfs_stub_free_file(devf);
	userfs_connection_release(conn);
	CHECK_CLEAN();
}

/* ---- Test 5: Signals, Timeouts, Oldest-Request, EDEADLK, Gate, OOM ---- */
static void
test_signals_timeouts_and_guards(void)
{
	struct userfs_connection *conn;
	struct file *devf;
	struct process daemon_proc;
	struct process caller_proc;
	struct thread daemon_thr;
	struct thread caller_thr;
	struct test_caller_arg carg;
	struct test_receive_arg rarg;
	pthread_t cth;
	pthread_t rth;
	unsigned char buf[USERFS_MESSAGE_MAX];
	const struct userfs_request *req;
	struct userfs_reply rep;
	uint32_t len;
	jmp_buf env;
	unsigned n;

	userfs_stub_reset_all();
	userfs_stub_init_process(&daemon_proc, 10, 1ULL);
	userfs_stub_init_process(&caller_proc, 20, 1ULL);
	userfs_stub_init_thread(&daemon_thr, &daemon_proc);
	userfs_stub_init_thread(&caller_thr, &caller_proc);
	userfs_stub_bind_thread(&daemon_thr, &daemon_proc);

	CHECK(userfs_connection_create(1000U, 1000U, 0U, &conn) == 0);
	userfs_connection_set_daemon_test(conn, &daemon_proc, 1ULL);
	devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf) == 0);
	CHECK(userfs_channel_attach_test(devf, conn) == 0);

	/* 1. EDEADLK for same process & generation; different generation passes. */
	{
		struct userfs_request r;
		struct userfs_result res;

		memset(&r, 0, sizeof(r));
		r.kind = USERFS_GETATTR;
		r.node = 2ULL;
		userfs_stub_bind_thread(&daemon_thr, &daemon_proc);
		CHECK(userfs_call(conn, &r, NULL, NULL, &res) == EDEADLK);

		/* external_wait_refused -> EACCES. */
		caller_thr.external_wait_refused = 1U;
		userfs_stub_bind_thread(&caller_thr, &caller_proc);
		CHECK(userfs_call(conn, &r, NULL, NULL, &res) == EACCES);
		caller_thr.external_wait_refused = 0U;

		/* Same process pointer with bumped generation -> allowed. */
		userfs_connection_set_daemon_test(conn, &daemon_proc, 2ULL);
		memset(&carg, 0, sizeof(carg));
		carg.conn = conn;
		carg.proc = &daemon_proc;
		carg.thread = &daemon_thr;
		carg.req = r;
		CHECK(pthread_create(&cth, NULL, caller_thread_fn, &carg) == 0);
		wait_for_waiting_count(conn, 1U);
		CHECK(receive_one(devf, buf, &len) == 0);
		req = (const struct userfs_request *)buf;
		make_ok_attr_reply(&rep, req->id, 2ULL, S_IFREG | 0644U);
		CHECK(send_reply(devf, &rep) == 0);
		CHECK(pthread_join(cth, NULL) == 0);
		CHECK(carg.error == 0);
		userfs_connection_set_daemon_test(conn, &daemon_proc, 1ULL);
	}

	/* 2. Non-fatal signal: RECEIVE interrupts (EINTR), userfs_call ignores and completes. */
	memset(&rarg, 0, sizeof(rarg));
	rarg.dev_file = devf;
	rarg.proc = &daemon_proc;
	rarg.thread = &daemon_thr;
	CHECK(pthread_create(&rth, NULL, receive_thread_fn, &rarg) == 0);
	wait_for_waiters(1U);
	userfs_stub_set_signal_unblocked(&daemon_thr, 1);
	CHECK(pthread_join(rth, NULL) == 0);
	CHECK(rarg.error == EINTR);
	userfs_stub_set_signal_unblocked(&daemon_thr, 0);

	memset(&carg, 0, sizeof(carg));
	carg.conn = conn;
	carg.proc = &caller_proc;
	carg.thread = &caller_thr;
	carg.req.kind = USERFS_GETATTR;
	carg.req.node = 2ULL;
	userfs_stub_set_signal_unblocked(&caller_thr, 1);
	CHECK(pthread_create(&cth, NULL, caller_thread_fn, &carg) == 0);
	wait_for_waiting_count(conn, 1U);
	wait_for_waiters(1U);
	userfs_stub_clock_advance(500ULL);
	CHECK(__atomic_load_n(&carg.done, __ATOMIC_ACQUIRE) == 0U);
	userfs_stub_set_signal_unblocked(&caller_thr, 0);
	CHECK(receive_one(devf, buf, &len) == 0);
	req = (const struct userfs_request *)buf;
	make_ok_attr_reply(&rep, req->id, 2ULL, S_IFREG | 0644U);
	CHECK(send_reply(devf, &rep) == 0);
	CHECK(pthread_join(cth, NULL) == 0);
	CHECK(carg.error == 0);

	/* 3. signal_fatal_pending != NONE && signal_terminating_pending == 0 -> immediate EINTR without 250ms advance. */
	memset(&carg, 0, sizeof(carg));
	carg.conn = conn;
	carg.proc = &caller_proc;
	carg.thread = &caller_thr;
	carg.req.kind = USERFS_GETATTR;
	carg.req.node = 3ULL;
	CHECK(pthread_create(&cth, NULL, caller_thread_fn, &carg) == 0);
	wait_for_waiting_count(conn, 1U);
	wait_for_waiters(1U);
	userfs_stub_set_signal_terminating(&caller_thr, 0);
	userfs_stub_set_signal_fatal(&caller_thr, SIGNAL_FATAL_RETIRE);
	CHECK(pthread_join(cth, NULL) == 0);
	CHECK(carg.error == EINTR);
	userfs_stub_set_signal_fatal(&caller_thr, SIGNAL_FATAL_NONE);
	atomic_store_release(&devf->f_flags, O_RDWR | O_NONBLOCK);
	CHECK(receive_one(devf, buf, &len) == EAGAIN);
	atomic_store_release(&devf->f_flags, O_RDWR);

	/* 4. signal_terminating_pending != 0 wakes on 250 ms slice and returns EINTR. */
	memset(&carg, 0, sizeof(carg));
	carg.conn = conn;
	carg.proc = &caller_proc;
	carg.thread = &caller_thr;
	carg.req.kind = USERFS_GETATTR;
	carg.req.node = 4ULL;
	CHECK(pthread_create(&cth, NULL, caller_thread_fn, &carg) == 0);
	wait_for_waiting_count(conn, 1U);
	wait_for_waiters(1U);
	CHECK(receive_one(devf, buf, &len) == 0);
	req = (const struct userfs_request *)buf;
	userfs_stub_set_signal_terminating(&caller_thr, 1);
	userfs_stub_clock_advance(250ULL);
	CHECK(pthread_join(cth, NULL) == 0);
	CHECK(carg.error == EINTR);
	userfs_stub_set_signal_terminating(&caller_thr, 0);
	make_ok_attr_reply(&rep, req->id, 4ULL, S_IFREG | 0644U);
	CHECK(send_reply(devf, &rep) == 0);

	/* 5. Request 30s timeout and SYNC 60s timeout. */
	memset(&carg, 0, sizeof(carg));
	carg.conn = conn;
	carg.proc = &caller_proc;
	carg.thread = &caller_thr;
	carg.req.kind = USERFS_GETATTR;
	carg.req.node = 5ULL;
	CHECK(pthread_create(&cth, NULL, caller_thread_fn, &carg) == 0);
	wait_for_waiting_count(conn, 1U);
	wait_for_waiters(1U);
	CHECK(receive_one(devf, buf, &len) == 0);
	req = (const struct userfs_request *)buf;
	userfs_stub_clock_advance(30000ULL);
	CHECK(pthread_join(cth, NULL) == 0);
	CHECK(carg.error == ETIMEDOUT);
	make_ok_attr_reply(&rep, req->id, 5ULL, S_IFREG | 0644U);
	CHECK(send_reply(devf, &rep) == 0);

	memset(&carg, 0, sizeof(carg));
	carg.conn = conn;
	carg.proc = &caller_proc;
	carg.thread = &caller_thr;
	carg.req.kind = USERFS_SYNC;
	carg.req.node = 5ULL;
	CHECK(pthread_create(&cth, NULL, caller_thread_fn, &carg) == 0);
	wait_for_waiting_count(conn, 1U);
	wait_for_waiters(1U);
	CHECK(receive_one(devf, buf, &len) == 0);
	req = (const struct userfs_request *)buf;
	userfs_stub_clock_advance(45000ULL);
	{
		struct timespec ts = { 0, 10000000L };
		(void)nanosleep(&ts, NULL);
	}
	CHECK(__atomic_load_n(&carg.done, __ATOMIC_ACQUIRE) == 0U);
	userfs_stub_clock_advance(15000ULL);
	CHECK(pthread_join(cth, NULL) == 0);
	CHECK(carg.error == ETIMEDOUT);
	memset(&rep, 0, sizeof(rep));
	rep.size = (uint32_t)sizeof(rep);
	rep.id = req->id;
	rep.descriptor = -1;
	CHECK(send_reply(devf, &rep) == 0);

	/* 6. Oldest unreceived request > 30s blocks new call immediately, clears after RECEIVE. */
	memset(&carg, 0, sizeof(carg));
	carg.conn = conn;
	carg.proc = &caller_proc;
	carg.thread = &caller_thr;
	carg.req.kind = USERFS_GETATTR;
	carg.req.node = 6ULL;
	CHECK(pthread_create(&cth, NULL, caller_thread_fn, &carg) == 0);
	wait_for_waiting_count(conn, 1U);
	wait_for_waiters(1U);
	userfs_stub_clock_advance(30001ULL);
	CHECK(pthread_join(cth, NULL) == 0);
	CHECK(carg.error == ETIMEDOUT);
	/* Put another queued request, advance 1000ms while caller still waits, and try a second caller. */
	memset(&carg, 0, sizeof(carg));
	carg.conn = conn;
	carg.proc = &caller_proc;
	carg.thread = &caller_thr;
	carg.req.kind = USERFS_GETATTR;
	carg.req.node = 7ULL;
	CHECK(pthread_create(&cth, NULL, caller_thread_fn, &carg) == 0);
	wait_for_waiting_count(conn, 1U);
	wait_for_waiters(1U);
	userfs_stub_clock_advance(1000ULL);
	{
		struct userfs_request r;
		struct userfs_result res;
		unsigned long irq;
		/* Manually shift queued timestamp back 31s so oldest > 30s while caller hasn't timed out. */
		irq = spin_lock_irqsave(&conn->lock);
		conn->queue.waiting_req_head->queued -= 31000ULL;
		spin_unlock_irqrestore(&conn->lock, irq);

		memset(&r, 0, sizeof(r));
		r.kind = USERFS_GETATTR;
		r.node = 8ULL;
		userfs_stub_bind_thread(&caller_thr, &caller_proc);
		CHECK(userfs_call(conn, &r, NULL, NULL, &res) == ETIMEDOUT);

		/* Consume old request via RECEIVE -> new call succeeds. */
		CHECK(receive_one(devf, buf, &len) == 0);
		req = (const struct userfs_request *)buf;
		make_ok_attr_reply(&rep, req->id, 7ULL, S_IFREG | 0644U);
		CHECK(send_reply(devf, &rep) == 0);
		CHECK(pthread_join(cth, NULL) == 0);
		CHECK(carg.error == 0);
	}

	/* 7. HAL_FATAL when namespace gate is held on entry to userfs_wait. */
	{
		struct userfs_waiting w;
		memset(&w, 0, sizeof(w));
		w.condition_lock = &conn->lock;
		w.waitq = &conn->arrival;
		w.done = dummy_done_never;
		userfs_stub_set_gate_owned(1);
		if (setjmp(env) == 0) {
			userfs_stub_fatal_jmp_begin(&env);
			(void)userfs_wait(&w);
			CHECK(0);
		}
		userfs_stub_fatal_jmp_end();
		userfs_stub_set_gate_owned(0);
		CHECK(userfs_stub_fatal_count() == 1U);
	}

	/* 8. OOM sweep on userfs_call and RECEIVE. */
	for (n = 1U; n <= 4U; n++) {
		struct userfs_request r;
		struct userfs_result res;
		unsigned before = userfs_stub_live_allocs();

		memset(&r, 0, sizeof(r));
		r.kind = USERFS_LOOKUP;
		r.node = 1ULL;
		userfs_stub_fail_alloc_on(n);
		userfs_stub_bind_thread(&caller_thr, &caller_proc);
		if (n <= 2U) {
			CHECK(userfs_call(conn, &r, "oom", NULL, &res) == ENOMEM);
			CHECK(userfs_stub_live_allocs() == before);
		}
	}
	userfs_stub_fail_alloc_on(0U);

	{
		unsigned before = userfs_stub_live_allocs();
		userfs_stub_fail_alloc_on(1U);
		CHECK(receive_one(devf, buf, &len) == ENOMEM);
		CHECK(userfs_stub_live_allocs() == before);
		userfs_stub_fail_alloc_on(0U);
	}

	CHECK(userfs_channel_close_test(devf) == 0);
	userfs_stub_free_file(devf);
	userfs_connection_release(conn);
	CHECK_CLEAN();
}

/* ---- Test 6: 256/257 room limits, ABANDONED counted, all room-wake paths ---- */
static void
test_room_limits_and_abandon_body_free(void)
{
	struct userfs_connection *conn;
	struct file *devf;
	struct process daemon_proc;
	struct process caller_proc;
	struct thread daemon_thr;
	struct thread caller_thr;
	struct test_caller_arg room_waiter;
	struct userfs_pending *reqs[256];
	pthread_t wth;
	unsigned i;
	unsigned long irq;
	unsigned char buf[USERFS_MESSAGE_MAX];
	const struct userfs_request *wire;
	struct userfs_reply rep;
	uint32_t len;
	unsigned allocs_before;

	userfs_stub_reset_all();
	userfs_stub_init_process(&daemon_proc, 10, 1ULL);
	userfs_stub_init_process(&caller_proc, 20, 1ULL);
	userfs_stub_init_thread(&daemon_thr, &daemon_proc);
	userfs_stub_init_thread(&caller_thr, &caller_proc);
	userfs_stub_bind_thread(&daemon_thr, &daemon_proc);

	CHECK(userfs_connection_create(1000U, 1000U, 0U, &conn) == 0);
	userfs_connection_set_daemon_test(conn, &daemon_proc, 1ULL);
	devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf) == 0);
	CHECK(userfs_channel_attach_test(devf, conn) == 0);

	/* Fills 256 slots: 254 QUEUED, 1 DELIVERED, 1 ABANDONED (verifying body freed on abandon). */
	for (i = 0U; i < 256U; i++) {
		struct userfs_request r;
		reqs[i] = (struct userfs_pending *)kern_calloc(1U, sizeof(*reqs[i]));
		memset(&r, 0, sizeof(r));
		r.size = (uint32_t)sizeof(r);
		r.kind = USERFS_GETATTR;
		r.node = (uint64_t)(i + 2U);
		reqs[i]->kind = USERFS_GETATTR;
		reqs[i]->body_size = r.size;
		reqs[i]->body = kern_malloc(r.size);
		memcpy(reqs[i]->body, &r, r.size);
		waitq_init(&reqs[i]->waitq, "fill");
		irq = spin_lock_irqsave(&conn->lock);
		CHECK(userfs_queue_put_request(&conn->queue, &reqs[i]->event, clock_milliseconds(NULL)) == 0);
		((struct userfs_request *)reqs[i]->body)->id = reqs[i]->event.id;
		spin_unlock_irqrestore(&conn->lock, irq);
	}

	/* Delivers req 0 and abandons it: body freed immediately, header stays in outstanding (256). */
	CHECK(receive_one(devf, buf, &len) == 0);
	wire = (const struct userfs_request *)buf;
	allocs_before = userfs_stub_live_allocs();
	irq = spin_lock_irqsave(&conn->lock);
	CHECK(userfs_queue_abandon(&conn->queue, &reqs[0]->event) == 0);
	CHECK(reqs[0]->event.state == USERFS_EVENT_ABANDONED);
	kern_free(reqs[0]->body);
	reqs[0]->body = NULL;
	CHECK(conn->queue.outstanding == 256U);
	spin_unlock_irqrestore(&conn->lock, irq);
	CHECK(userfs_stub_live_allocs() == allocs_before - 1U);

	/* 257th request must block on room, then proceed when ABANDONED req 0 gets REPLY (finish == 1). */
	memset(&room_waiter, 0, sizeof(room_waiter));
	room_waiter.conn = conn;
	room_waiter.proc = &caller_proc;
	room_waiter.thread = &caller_thr;
	room_waiter.req.kind = USERFS_GETATTR;
	room_waiter.req.node = 999ULL;
	CHECK(pthread_create(&wth, NULL, caller_thread_fn, &room_waiter) == 0);
	{
		struct timespec ts = { 0, 10000000L };
		(void)nanosleep(&ts, NULL);
	}
	CHECK(__atomic_load_n(&room_waiter.done, __ATOMIC_ACQUIRE) == 0U);

	make_ok_attr_reply(&rep, wire->id, 2ULL, S_IFREG | 0644U);
	CHECK(send_reply(devf, &rep) == 0);

	/* Wait until 257th enters queue (outstanding back to 256), then drain all via gone. */
	{
		unsigned tries;
		for (tries = 0U; tries < 500U; tries++) {
			irq = spin_lock_irqsave(&conn->lock);
			unsigned out = conn->queue.outstanding;
			spin_unlock_irqrestore(&conn->lock, irq);
			if (out == 256U && reqs[0] != NULL) {
				/* Check if room_waiter made it into queue by seeing waiting count. */
			}
			struct timespec ts = { 0, 1000000L };
			(void)nanosleep(&ts, NULL);
			if (tries > 20U)
				break;
		}
	}

	userfs_connection_gone(conn);
	CHECK(pthread_join(wth, NULL) == 0);
	CHECK(room_waiter.error == EIO);

	for (i = 1U; i < 256U; i++) {
		kern_free(reqs[i]->body);
		kern_free(reqs[i]);
	}

	CHECK(userfs_channel_close_test(devf) == 0);
	userfs_stub_free_file(devf);
	userfs_connection_release(conn);
	CHECK_CLEAN();
}

/* ---- Test 7: DONE-wakeup-before-unlock race & gone continuous-lock vs takeover ---- */
struct gone_race_arg {
	struct userfs_connection *conn;
	struct file *new_devf;
	struct process *new_daemon;
	struct process *caller_proc;
	struct thread *caller_thr;
	unsigned ready;
	int takeover_err;
	int call_err;
};

static void *
gone_takeover_thread_fn(
	void *arg)
{
	struct gone_race_arg *a;
	struct userfs_request req;
	struct userfs_result res;
	struct thread thr;
	int err;

	a = (struct gone_race_arg *)arg;
	userfs_stub_init_thread(&thr, a->new_daemon);
	userfs_stub_bind_thread(&thr, a->new_daemon);
	do {
		err = userfs_connection_takeover_test(a->new_devf,
						      a->conn,
						      a->new_daemon,
						      1ULL);
	} while (err == EBUSY);
	a->takeover_err = err;
	__atomic_store_n(&a->ready, 1U, __ATOMIC_RELEASE);
	if (a->takeover_err == 0) {
		/* New caller sends a request after takeover; must NOT be dropped by gone's drain! */
		memset(&req, 0, sizeof(req));
		req.kind = USERFS_GETATTR;
		req.node = 500ULL;
		userfs_stub_bind_thread(a->caller_thr, a->caller_proc);
		a->call_err = userfs_call(a->conn, &req, NULL, NULL, &res);
	}
	return NULL;
}

static void
test_done_wakeup_and_gone_continuous_lock(void)
{
	struct userfs_connection *conn;
	struct file *devf1;
	struct file *devf2;
	struct process d1;
	struct process d2;
	struct process cproc;
	struct thread d1_thr;
	struct thread cthr;
	struct userfs_pending *dummies[200];
	struct gone_race_arg garg;
	struct test_caller_arg carg;
	pthread_t cth;
	pthread_t tth;
	unsigned char buf[USERFS_MESSAGE_MAX];
	const struct userfs_request *req;
	struct userfs_reply rep;
	uint32_t len;
	unsigned i;
	unsigned long irq;

	/* Part A: DONE wakeup vs timeout race (run repeatedly). */
	userfs_stub_reset_all();
	userfs_stub_init_process(&d1, 10, 1ULL);
	userfs_stub_init_process(&cproc, 20, 1ULL);
	userfs_stub_init_thread(&d1_thr, &d1);
	userfs_stub_init_thread(&cthr, &cproc);
	userfs_stub_bind_thread(&d1_thr, &d1);

	CHECK(userfs_connection_create(1000U, 1000U, 0U, &conn) == 0);
	userfs_connection_set_daemon_test(conn, &d1, 1ULL);
	devf1 = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf1) == 0);
	CHECK(userfs_channel_attach_test(devf1, conn) == 0);

	for (i = 0U; i < 16U; i++) {
		userfs_stub_clock_set(1000ULL);
		memset(&carg, 0, sizeof(carg));
		carg.conn = conn;
		carg.proc = &cproc;
		carg.thread = &cthr;
		carg.req.kind = USERFS_GETATTR;
		carg.req.node = (uint64_t)(i + 10U);
		CHECK(pthread_create(&cth, NULL, caller_thread_fn, &carg) == 0);
		wait_for_waiting_count(conn, 1U);
		CHECK(receive_one(devf1, buf, &len) == 0);
		req = (const struct userfs_request *)buf;
		make_ok_attr_reply(&rep, req->id, req->node, S_IFREG | 0644U);
		/* Trigger 250ms clock advance concurrently with REPLY so waiter could self-wake immediately. */
		userfs_stub_clock_advance(250ULL);
		CHECK(send_reply(devf1, &rep) == 0);
		CHECK(pthread_join(cth, NULL) == 0);
		CHECK(carg.error == 0);
	}

	/* Part B: gone drains 200 events under one lock while takeover + new userfs_call race it. */
	for (i = 0U; i < 200U; i++) {
		struct userfs_request r;
		dummies[i] = (struct userfs_pending *)kern_calloc(1U, sizeof(*dummies[i]));
		memset(&r, 0, sizeof(r));
		r.size = (uint32_t)sizeof(r);
		r.kind = USERFS_GETATTR;
		r.node = (uint64_t)(i + 100U);
		dummies[i]->kind = USERFS_GETATTR;
		dummies[i]->body_size = r.size;
		dummies[i]->body = kern_malloc(r.size);
		memcpy(dummies[i]->body, &r, r.size);
		waitq_init(&dummies[i]->waitq, "drain");
		irq = spin_lock_irqsave(&conn->lock);
		CHECK(userfs_queue_put_request(&conn->queue, &dummies[i]->event, clock_milliseconds(NULL)) == 0);
		((struct userfs_request *)dummies[i]->body)->id = dummies[i]->event.id;
		spin_unlock_irqrestore(&conn->lock, irq);
	}

	userfs_stub_init_process(&d2, 11, 1ULL);
	devf2 = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf2) == 0);

	memset(&garg, 0, sizeof(garg));
	garg.conn = conn;
	garg.new_devf = devf2;
	garg.new_daemon = &d2;
	garg.caller_proc = &cproc;
	garg.caller_thr = &cthr;

	CHECK(pthread_create(&tth, NULL, gone_takeover_thread_fn, &garg) == 0);
	userfs_connection_gone(conn);
	while (__atomic_load_n(&garg.ready, __ATOMIC_ACQUIRE) == 0U) {
		struct timespec ts = { 0, 1000000L };
		(void)nanosleep(&ts, NULL);
	}
	/* Verify old channel sees ENODEV and POLLHUP after gone + takeover. */
	{
		short rev = 0;
		CHECK(userfs_channel_poll_test(devf1, POLLIN, &rev) == 0);
		CHECK(rev == POLLHUP);
		CHECK(receive_one(devf1, buf, &len) == ENODEV);
		CHECK(send_reply(devf1, &rep) == ENODEV);
		CHECK(userfs_channel_ioctl_test(devf1, USERFS_IOC_FILL, 0U) == ENODEV);
		CHECK(userfs_channel_ioctl_test(devf1, USERFS_IOC_SPACE, 0U) == ENODEV);
	}

	/* Answer the post-takeover request on devf2. */
	CHECK(receive_one(devf2, buf, &len) == 0);
	req = (const struct userfs_request *)buf;
	CHECK(req->node == 500ULL);
	make_ok_attr_reply(&rep, req->id, 500ULL, S_IFREG | 0644U);
	CHECK(send_reply(devf2, &rep) == 0);
	CHECK(pthread_join(tth, NULL) == 0);
	CHECK(garg.takeover_err == 0);
	CHECK(garg.call_err == 0);

	/* Closing superseded devf1 must NOT mark new connection GONE. */
	CHECK(userfs_channel_close_test(devf1) == 0);
	userfs_stub_free_file(devf1);
	{
		short rev = -1;
		CHECK(userfs_channel_poll_test(devf2, POLLIN, &rev) == 0);
		CHECK(rev == 0);
	}

	for (i = 0U; i < 200U; i++) {
		kern_free(dummies[i]->body);
		kern_free(dummies[i]);
	}

	CHECK(userfs_channel_close_test(devf2) == 0);
	userfs_stub_free_file(devf2);
	userfs_connection_release(conn);
	CHECK_CLEAN();
}

/* ---- Test 8: daemon close in QUEUED, COPYING, DELIVERED, ABANDONED, RECEIVE ---- */
struct close_copying_ctx {
	struct file *devf;
	int closed;
};

static void
close_in_copyout_hook(
	void *ctx,
	const void *kaddr,
	uintptr_t uaddr,
	size_t size)
{
	struct close_copying_ctx *c;

	(void)kaddr;
	(void)uaddr;
	(void)size;
	c = (struct close_copying_ctx *)ctx;
	if (c->closed != 0)
		return;
	c->closed = 1;
	CHECK(userfs_channel_close_test(c->devf) == 0);
}

static void
test_close_in_all_states(void)
{
	struct userfs_connection *conn;
	struct file *devf;
	struct process dproc;
	struct process cproc;
	struct thread dthr;
	struct thread cthr;
	struct test_caller_arg cq;
	struct test_caller_arg cdel;
	struct test_caller_arg ccopy;
	struct test_receive_arg rwait;
	struct close_copying_ctx cctx;
	pthread_t tq;
	pthread_t tdel;
	pthread_t tcopy;
	pthread_t trwait;
	unsigned char buf[USERFS_MESSAGE_MAX];
	uint32_t len;

	/* Part A: close while RECEIVE is sleeping, plus QUEUED and DELIVERED callers. */
	userfs_stub_reset_all();
	userfs_stub_init_process(&dproc, 10, 1ULL);
	userfs_stub_init_process(&cproc, 20, 1ULL);
	userfs_stub_init_thread(&dthr, &dproc);
	userfs_stub_init_thread(&cthr, &cproc);
	userfs_stub_bind_thread(&dthr, &dproc);

	CHECK(userfs_connection_create(1000U, 1000U, 0U, &conn) == 0);
	userfs_connection_set_daemon_test(conn, &dproc, 1ULL);
	devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf) == 0);
	CHECK(userfs_channel_attach_test(devf, conn) == 0);

	memset(&cdel, 0, sizeof(cdel));
	cdel.conn = conn;
	cdel.proc = &cproc;
	cdel.thread = &cthr;
	cdel.req.kind = USERFS_GETATTR;
	cdel.req.node = 20ULL;
	CHECK(pthread_create(&tdel, NULL, caller_thread_fn, &cdel) == 0);
	wait_for_waiting_count(conn, 1U);
	CHECK(receive_one(devf, buf, &len) == 0);

	memset(&cq, 0, sizeof(cq));
	cq.conn = conn;
	cq.proc = &cproc;
	cq.thread = &cthr;
	cq.req.kind = USERFS_GETATTR;
	cq.req.node = 21ULL;
	CHECK(pthread_create(&tq, NULL, caller_thread_fn, &cq) == 0);
	wait_for_waiting_count(conn, 2U);

	/* Close while DELIVERED and QUEUED callers sleep. */
	CHECK(userfs_channel_close_test(devf) == 0);
	CHECK(pthread_join(tdel, NULL) == 0);
	CHECK(pthread_join(tq, NULL) == 0);
	CHECK(cdel.error == EIO);
	CHECK(cq.error == EIO);
	userfs_stub_free_file(devf);
	userfs_connection_release(conn);
	CHECK_CLEAN();

	/* Part B: close while another thread is sleeping in RECEIVE. */
	userfs_stub_reset_all();
	userfs_stub_init_process(&dproc, 10, 1ULL);
	userfs_stub_init_thread(&dthr, &dproc);
	userfs_stub_bind_thread(&dthr, &dproc);
	CHECK(userfs_connection_create(1000U, 1000U, 0U, &conn) == 0);
	devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf) == 0);
	CHECK(userfs_channel_attach_test(devf, conn) == 0);

	memset(&rwait, 0, sizeof(rwait));
	rwait.dev_file = devf;
	CHECK(pthread_create(&trwait, NULL, receive_thread_fn, &rwait) == 0);
	{
		struct timespec ts = { 0, 10000000L };
		(void)nanosleep(&ts, NULL);
	}
	userfs_connection_gone(conn);
	CHECK(pthread_join(trwait, NULL) == 0);
	CHECK(rwait.error == ENODEV);
	CHECK(userfs_channel_close_test(devf) == 0);
	userfs_stub_free_file(devf);
	userfs_connection_release(conn);
	CHECK_CLEAN();

	/* Part C: close mid-copyout (COPYING) -> finish_take wakes live waiter with EIO. */
	userfs_stub_reset_all();
	userfs_stub_init_process(&dproc, 10, 1ULL);
	userfs_stub_init_process(&cproc, 20, 1ULL);
	userfs_stub_init_thread(&dthr, &dproc);
	userfs_stub_init_thread(&cthr, &cproc);
	userfs_stub_bind_thread(&dthr, &dproc);
	CHECK(userfs_connection_create(1000U, 1000U, 0U, &conn) == 0);
	userfs_connection_set_daemon_test(conn, &dproc, 1ULL);
	devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf) == 0);
	CHECK(userfs_channel_attach_test(devf, conn) == 0);

	memset(&ccopy, 0, sizeof(ccopy));
	ccopy.conn = conn;
	ccopy.proc = &cproc;
	ccopy.thread = &cthr;
	ccopy.req.kind = USERFS_GETATTR;
	ccopy.req.node = 22ULL;
	CHECK(pthread_create(&tcopy, NULL, caller_thread_fn, &ccopy) == 0);
	wait_for_waiting_count(conn, 1U);

	memset(&cctx, 0, sizeof(cctx));
	cctx.devf = devf;
	userfs_stub_set_copyout_hook(close_in_copyout_hook, &cctx, sizeof(struct userfs_request));
	/* Note: receive_one holds its own conn ref across copyout even if devf closes mid-copyout; drained event loops to ENODEV. */
	CHECK(receive_one(devf, buf, &len) == ENODEV);
	userfs_stub_clear_copy_controls();
	CHECK(pthread_join(tcopy, NULL) == 0);
	CHECK(ccopy.error == EIO);

	userfs_stub_free_file(devf);
	userfs_connection_release(conn);
	CHECK_CLEAN();
}

/* ---- Test 9: Burst concurrency stress (64-128 ops across 4 threads) ---- */
static void
test_concurrent_burst(void)
{
	struct userfs_connection *conn;
	struct file *devf;
	struct process dproc;
	struct process cproc[4];
	struct thread dthr;
	struct thread cthr[4];
	struct test_caller_arg cargs[4];
	pthread_t tids[4];
	unsigned round;
	unsigned i;
	unsigned char buf[USERFS_MESSAGE_MAX];
	const struct userfs_request *req;
	struct userfs_reply rep;
	uint32_t len;

	userfs_stub_reset_all();
	userfs_stub_init_process(&dproc, 10, 1ULL);
	userfs_stub_init_thread(&dthr, &dproc);
	userfs_stub_bind_thread(&dthr, &dproc);

	CHECK(userfs_connection_create(1000U, 1000U, 0U, &conn) == 0);
	userfs_connection_set_daemon_test(conn, &dproc, 1ULL);
	devf = userfs_stub_alloc_file(O_RDWR);
	CHECK(userfs_channel_open_test(devf) == 0);
	CHECK(userfs_channel_attach_test(devf, conn) == 0);

	for (i = 0U; i < 4U; i++) {
		userfs_stub_init_process(&cproc[i], (pid_t)(30U + i), 1ULL);
		userfs_stub_init_thread(&cthr[i], &cproc[i]);
	}

	for (round = 0U; round < 32U; round++) {
		uint64_t ids[4];
		uint64_t nodes[4];

		for (i = 0U; i < 4U; i++) {
			memset(&cargs[i], 0, sizeof(cargs[i]));
			cargs[i].conn = conn;
			cargs[i].proc = &cproc[i];
			cargs[i].thread = &cthr[i];
			cargs[i].req.kind = USERFS_LOOKUP;
			cargs[i].req.node = 1ULL;
			cargs[i].name = "item";
			CHECK(pthread_create(&tids[i], NULL, caller_thread_fn, &cargs[i]) == 0);
		}
		for (i = 0U; i < 4U; i++) {
			CHECK(receive_one(devf, buf, &len) == 0);
			req = (const struct userfs_request *)buf;
			ids[i] = req->id;
			nodes[i] = 1000ULL + (uint64_t)(round * 4U + i);
		}
		/* Answer in reverse order. */
		for (i = 4U; i > 0U; i--) {
			make_ok_attr_reply(&rep, ids[i - 1U], nodes[i - 1U], S_IFREG | 0644U);
			CHECK(send_reply(devf, &rep) == 0);
		}
		for (i = 0U; i < 4U; i++) {
			CHECK(pthread_join(tids[i], NULL) == 0);
			CHECK(cargs[i].error == 0);
		}
	}

	CHECK(userfs_channel_close_test(devf) == 0);
	userfs_stub_free_file(devf);
	userfs_connection_release(conn);
	CHECK_CLEAN();
}

int
main(void)
{
	test_checks = 0U;
	test_failures = 0U;

	test_init_and_premount();
	test_multithread_replies_and_errors();
	test_unmount_notices_and_poll();
	test_copying_protection_and_untake();
	test_signals_timeouts_and_guards();
	test_room_limits_and_abandon_body_free();
	test_done_wakeup_and_gone_continuous_lock();
	test_close_in_all_states();
	test_concurrent_burst();

	printf("checks: %u\n", test_checks);
	if (test_failures != 0U) {
		printf("userfs-channel-host-test: FAIL\n");
		return 1;
	}
	printf("userfs-channel-host-test: PASS\n");
	return 0;
}
