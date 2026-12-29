/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * BSD socket
 */

#ifndef KERN_KERN_NET_SOCKET_H
#define KERN_KERN_NET_SOCKET_H

#include <kern/fd-object.h>
#include <kern/atomic.h>
#include <kern/lock.h>
#include <kern/waitq.h>
#include <uapi/socket.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/types.h>

/*
 * The number of sockets the whole system may hold at once.
 *
 * Sockets are allocated one by one, so this is a guard against a runaway
 * program rather than the size of a table; every socket is also an open
 * file, and the file pool (2048) stays the larger of the two.  A desktop
 * session holds many unix sockets and an SSH session three or four
 * (BUG-107: the former 32 refused the sixth parallel SSH session).
 */
#define SOCKET_MAX 1024U

/*
 * The number of sockets of one broadcast family (raw ICMP, packet, route)
 * that may exist at once.
 *
 * Those families copy every packet or event to each of their sockets
 * from a snapshot on the kernel stack, so creating one more than the
 * snapshot holds is refused rather than silently left out of delivery.
 */
#define SOCKET_BROADCAST_MAX 32U
/*
 * The datagrams a socket's receive queue holds: an internet datagram
 * socket holds as many as its SO_RCVBUF fills, but never fewer than this.
 */
#define SOCKET_RECEIVE_MESSAGES_MAX 8U
/*
 * The jumbo packets a datagram socket's receive queue holds at most; all
 * such queues together leave the drivers' reserve (PACKET_BUF_JUMBO_RESERVE)
 * of the jumbo packets free.
 */
#define SOCKET_RECEIVE_JUMBO_MAX 8U
#define SOCKET_BUFFER_DEFAULT (64U * 1024U)
#define SOCKET_BUFFER_MIN 2048U
/*
 * The largest SO_SNDBUF or SO_RCVBUF a socket takes, unless its protocol
 * sets another (struct socket's buffer_max_bytes; TCP takes more).
 */
#define SOCKET_BUFFER_MAX (1024U * 1024U)
/*
 * The bytes each packet of a stream's receive queue holds at least, but
 * the last (socket_enqueue_stream fills a packet holding fewer before it
 * queues another), so that a queue of N packets more takes N times this
 * many bytes however the peer cuts its segments.
 */
#define SOCKET_STREAM_PACKET_BYTES 1024U

struct file;
struct filedesc;
struct cwdinfo;
struct ucred;
struct packet_buf;
struct socket;
struct uaccess_pin;
struct thread;
struct path;

enum socket_lifecycle { SOCKET_OPEN = 1, SOCKET_CLOSING, SOCKET_CLOSED };

/*
 * What a received datagram came with besides its data and its sender, as
 * recvmsg gives it in control messages.
 *
 * The protocol fills it for the datagram it hands over, from what was kept
 * on the packet for a socket that asked for it; each part not kept stays
 * as socket_receive_info_clear left it.
 */
struct socket_receive_info {
	/* The hop limit of an IPv6 datagram, or -1 when not kept. */
	int hop_limit;
	/* The Type of Service byte or traffic class, or -1 when not kept. */
	int traffic_class;
	/* Which IP version traffic_class is of: 4 or 6 (0 with none). */
	int traffic_class_version;
	/* Whether the time the datagram was queued is given. */
	int time_known;
	/* That time by the realtime clock: seconds and nanoseconds. */
	int64_t seconds;
	int32_t nanoseconds;
};

struct socket_ops {
	int (*bind)(struct socket *, const struct sockaddr *, socklen_t);
	int (*connect)(struct socket *, const struct sockaddr *, socklen_t,
		       unsigned);
	int (*listen)(struct socket *, int);
	int (*accept)(struct socket *, struct socket **, struct sockaddr *,
		      socklen_t *, unsigned);
	ssize_t (*sendto)(struct socket *, const void *, size_t, int,
			  const struct sockaddr *, socklen_t);
	/*
	 * sendto without an address from a user buffer the caller has pinned
	 * (length bytes at offset in the pin), copied straight into the
	 * protocol's own buffers rather than through the system call's bounce
	 * buffer; NULL where the protocol takes kernel buffers only (write(2)
	 * then bounces).
	 */
	ssize_t (*send_pinned)(struct socket *, const struct uaccess_pin *, size_t, size_t, int);
	ssize_t (*recvfrom)(struct socket *, void *, size_t, int,
			    struct sockaddr *, socklen_t *);
	/*
	 * recvfrom without an address, straight into a user buffer of the
	 * current vmspace: the protocol waits first, then pins the pages of
	 * only what it gives.  NULL where the protocol fills kernel buffers only.
	 */
	ssize_t (*recv_user)(struct socket *, uintptr_t, size_t, int);
	/*
	 * recvfrom that also gives what the datagram came with (its hop
	 * limit, traffic class, the time it was queued), for recvmsg; NULL
	 * where the protocol keeps none of it.
	 */
	ssize_t (*recvfrom_info)(struct socket *, void *, size_t, int,
				 struct sockaddr *, socklen_t *,
				 struct socket_receive_info *);
	int (*shutdown)(struct socket *, int);
	int (*getsockname)(struct socket *, struct sockaddr *, socklen_t *);
	int (*getpeername)(struct socket *, struct sockaddr *, socklen_t *);
	int (*setsockopt)(struct socket *, int, int, const void *, socklen_t);
	/* Told that SO_KEEPALIVE changed, so an idle timer can be armed. */
	void (*keepalive_changed)(struct socket *);
	int (*getsockopt)(struct socket *, int, int, void *, socklen_t *);
	int (*ioctl)(struct socket *, unsigned long, uintptr_t);
	int (*poll)(struct socket *, short, short *);
	/*
	 * How many bytes are queued for reading, for FIONREAD; called with the
	 * socket's lock held.  NULL where the protocol queues what it receives
	 * in the socket's own receive queue, whose byte count is then used.
	 */
	size_t (*readable_bytes)(struct socket *);
	void (*buffer_changed)(struct socket *, int);
	void (*endpoint_close)(struct socket *);
	void (*close)(struct socket *);
};

struct socket {
	int family;
	int type;
	int protocol;
	int state;
	int error;
	unsigned flags;
	refcount_t refs;
	struct spinlock lock;
	struct wait_queue receive_waitq;
	struct wait_queue receive_space_waitq;
	struct wait_queue send_waitq;
	struct wait_queue connect_waitq;
	struct wait_queue accept_waitq;
	enum socket_lifecycle lifecycle;
	const struct socket_ops *ops;
	void *private_data;
	struct packet_buf *receive_head;
	struct packet_buf *receive_tail;
	unsigned receive_packets;
	/*
	 * The jumbo packets among them (socket_enqueue_packet keeps a datagram
	 * socket's to SOCKET_RECEIVE_JUMBO_MAX, and all such sockets' together
	 * to the pool's jumbo packets less the drivers' reserve); guarded by
	 * the lock.
	 */
	unsigned receive_jumbo;
	size_t receive_bytes;
	size_t receive_packet_limit;
	size_t receive_hiwat_bytes;
	size_t send_hiwat_bytes;
	/*
	 * The largest SO_SNDBUF or SO_RCVBUF taken: SOCKET_BUFFER_MAX, or what
	 * the protocol set as it made the socket.  Never changes after.
	 */
	size_t buffer_max_bytes;
	uint64_t receive_timeout_ticks;
	uint64_t send_timeout_ticks;
	unsigned reuse_address;
	unsigned keepalive;
	/*
	 * SO_TIMESTAMP: set, a datagram protocol notes the realtime clock as
	 * it queues each datagram, for recvmsg to give.  Written and read
	 * under the lock by setsockopt, read without it as datagrams arrive
	 * (a datagram queued while it changes may go either way).
	 */
	unsigned timestamp;
	unsigned read_shutdown;
	unsigned write_shutdown;
	/*
	 * Set, and never cleared, once poll or select has looked at the
	 * socket.  The frequent readiness changes of a socket no one polls
	 * (each segment queued, each acknowledgement that frees room) then
	 * skip the system-wide poll channel, which would wake every polling
	 * thread of the system to scan its descriptors again.  Written and
	 * read atomically, with a full fence on both sides (socket_poll_watch,
	 * socket_poll_notify).
	 */
	unsigned polled;
};

#define SOCKET_IO_NONBLOCK 0x0001U
#define SOCKET_IO_NOSIGNAL 0x0002U

struct socket_file_ref {
	struct file *file;
	struct socket *socket;
};

struct unix_recv_transaction {
	struct socket *socket;
	void *packet;
	uint64_t token;
	size_t copied;
	unsigned datagram;
	unsigned file_count;
	unsigned data_truncated;
	unsigned control_truncated;
	unsigned active;
	struct fd_object objects[KERN_MSG_FD_MAX];
};

struct socket_family_ops {
	int (*create)(int type, int protocol, struct socket **result);
};

void socket_core_init(void);
int socket_family_register(int family, const struct socket_family_ops *ops);
int socket_create(int family, int type, int protocol, struct socket **result);
int socket_setsockopt_common(struct socket *socket, int level, int option,
			     const void *value, socklen_t length);
int socket_getsockopt_common(struct socket *socket, int level, int option,
			     void *value, socklen_t *length);
void socket_init_object(struct socket *socket, int family, int type,
			int protocol, const struct socket_ops *ops);
void socket_ref(struct socket *socket);
int socket_tryref(struct socket *socket);
void socket_close_endpoint(struct socket *socket);
void socket_release(struct socket *socket);
int socket_enqueue_packet(struct socket *socket, struct packet_buf *packet);
int socket_enqueue_stream(struct socket *socket, struct packet_buf *packet);
int socket_enqueue_stream_advance(struct socket *socket, struct packet_buf *packet, uint32_t *next);
int socket_enqueue_stream_locked(struct socket *socket, struct packet_buf *packet, uint32_t *next, int *copied);
int socket_stream_takes_locked(const struct socket *socket, size_t length, unsigned packets);
/*
 * The longest datagram a socket sends or receives in one call: for the
 * Internet families what a packet holds up to the 65535 bytes their 16-bit
 * lengths count; a standard packet's storage for AF_UNIX, whose datagrams
 * stay standard packets; one frame's storage for the others.
 */
size_t socket_datagram_max(const struct socket *socket);
void socket_poll_watch(struct socket *socket);
void socket_poll_notify(struct socket *socket);
int socket_enqueue_packet_wait(struct socket *socket, struct packet_buf *packet,
			       int flags, uint64_t timeout_ticks);
int socket_requeue_packet_front(struct socket *socket,
				struct packet_buf *packet);
int socket_dequeue_packet(struct socket *socket, int flags,
			  struct packet_buf **result);
/*
 * Stream receive helpers that separate waiting from dequeuing:
 * - socket_wait_stream acquires socket->lock, waits until data or an EOF
 *   marker is queued, and reports the queued byte count (0 for an EOF marker)
 *   before releasing socket->lock.
 * - socket_take_stream acquires socket->lock without waiting, unlinks a chain
 *   of packets totaling up to limit bytes (setting *partial if the last packet
 *   exceeds limit), transfers ownership of the returned chain to the caller,
 *   and wakes receive_space_waitq once.
 * - socket_return_stream consumes the caller-owned chain, acquires socket->lock
 *   once, prepends the packets to the head in order (or frees them if the
 *   socket is no longer open), wakes one receiver, and notifies pollers.
 */
int socket_wait_stream(struct socket *socket, int flags, size_t *queued);
struct packet_buf *socket_take_stream(struct socket *socket, size_t limit,
				      int *partial);
void socket_return_stream(struct socket *socket, struct packet_buf *list);
int socket_file_create(struct socket *socket, struct file **result);
int socket_file_reserve(struct file **result);
int socket_file_attach(struct file *file, struct socket *socket);
struct socket *socket_from_file(struct file *file);
/*
 * Whether write(2) on the file goes straight from the caller's pinned
 * pages into the socket (socket_file_write_pinned), and the write itself.
 */
int socket_file_takes_pinned(struct file *file);
ssize_t socket_file_write_pinned(struct file *file, const struct uaccess_pin *pin, size_t length);
/*
 * Whether read(2) on the file goes straight into the caller's user buffer
 * from the protocol (socket_file_read_user), and the read itself.
 */
int socket_file_takes_user_reads(struct file *file);
ssize_t socket_file_read_user(struct file *file, uintptr_t address,
			      size_t length);
int socket_file_ref_get(struct filedesc *fd, int descriptor,
			struct socket_file_ref *reference);
void socket_file_ref_put(struct socket_file_ref *reference);
unsigned socket_file_effective_flags(const struct socket_file_ref *reference,
				     int message_flags);
int socket_take_error(struct socket *socket);
void socket_receive_info_clear(struct socket_receive_info *info);
void socket_receive_info_take(const struct packet_buf *packet, struct socket_receive_info *info);
void socket_set_error(struct socket *socket, int error);
void socket_wake_receive(struct socket *socket);
void socket_wake_send(struct socket *socket);
void socket_wake_connect(struct socket *socket);
void socket_wake_accept(struct socket *socket);
int socket_poll_common(struct socket *socket, short events, short *revents);
unsigned socket_count_current(void);

int packet_socket_init(void);
int route_socket_init(void);
int unix_socket_init(void);
int unix_socket_pair_create(int type, int protocol,
			    const struct kern_peercred *creator,
			    struct socket **left_result,
			    struct socket **right_result);
/* These calls consume owned references on success and failure. */
ssize_t unix_socket_send_objects(struct socket *socket, const void *buffer, size_t length, int flags, const struct sockaddr *address, socklen_t address_length, struct fd_object *objects, unsigned count);
ssize_t unix_socket_send_objects_at(struct socket *socket, struct cwdinfo *context, const struct ucred *cred, const void *buffer, size_t length, int flags, const struct sockaddr *address, socklen_t address_length, struct fd_object *objects, unsigned count);
ssize_t unix_socket_send_message(struct socket *socket, const void *buffer,
				 size_t length, int flags,
				 const struct sockaddr *address,
				 socklen_t address_length, struct file **files,
				 unsigned count);
ssize_t unix_socket_send_message_at(struct socket *socket,
				    struct cwdinfo *context,
				    const struct ucred *cred,
				    const void *buffer, size_t length,
				    int flags, const struct sockaddr *address,
				    socklen_t address_length,
				    struct file **files, unsigned count);
ssize_t unix_socket_receive_message(struct socket *socket, void *buffer,
				    size_t length, int flags,
				    struct sockaddr *address,
				    socklen_t *address_length,
				    struct file **files, unsigned *file_count,
				    unsigned *control_truncated);
ssize_t unix_socket_receive_begin(struct socket *socket, void *buffer,
				  size_t length, int flags,
				  struct sockaddr *address,
				  socklen_t *address_length,
				  unsigned file_capacity,
				  struct unix_recv_transaction *transaction);
void unix_socket_receive_commit(struct unix_recv_transaction *transaction);
void unix_socket_receive_abort(struct unix_recv_transaction *transaction);
int unix_socket_bind_path(struct socket *socket, struct cwdinfo *context,
			  const struct ucred *cred, mode_t umask,
			  const struct sockaddr *address, socklen_t length);
int unix_socket_listen(struct socket *socket, int backlog,
		       const struct kern_peercred *listener);
int unix_socket_connect_path(struct socket *socket, struct cwdinfo *context,
			     const struct ucred *cred,
			     const struct kern_peercred *connector,
			     const struct sockaddr *address, socklen_t length,
			     unsigned io_flags);
int unix_socket_bound_path_matches(struct socket *socket,
				   const struct path *path);
void packet_socket_deliver(const struct packet_buf *packet,
			   const uint8_t source[6], uint8_t packet_type);
void route_socket_notify(unsigned ifindex, uint64_t device_generation,
			 unsigned device_flags, unsigned transition);
struct in6_addr;
void route_socket_notify_routeradv(unsigned ifindex, const struct in6_addr *source, const void *message, size_t length);
void route_socket_notify_address(unsigned ifindex, const struct in6_addr *address, unsigned prefixlen, unsigned transition, unsigned flags);
void route_socket_notify_neighbor(unsigned ifindex, const struct in6_addr *address, unsigned transition, int router);

#endif
