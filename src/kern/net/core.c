/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The network core.
 *
 * Received packets are queued for one worker thread, which also polls
 * the devices and runs the TCP and WLAN timers.  Producers advance a
 * generation under the input lock before waking the worker, so that a
 * wakeup can never be lost between the worker's last check and its
 * sleep.  The loopback device and the protocol subsystems are set up
 * here.
 */

#include "kern/net.h"
#include "kern/net/net-device.h"
#include "kern/net/packet-buf.h"
#include "kern/net/socket.h"
#include "kern/net/ethernet.h"
#include "kern/net/inet-socket.h"
#include "kern/net/route.h"
#include "kern/net/wlan.h"
#include "internal.h"
#include "ipv6.h"
#include "reassembly.h"
#include "kern/clock.h"
#include "kern/lock.h"
#include "kern/sched.h"
#include "kern/thread.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <hal/hal.h>
#include <stdbool.h>
#include "kern/klog.h"

#define NET_POLL_BUDGET 16U
#define NET_WORK_BUDGET 32U
#define NET_INPUT_QUEUE_LIMIT PACKET_BUF_POOL_COUNT

/* How long the shutdown waits for the network producers to retire. */
#define NET_SHUTDOWN_LIMIT_MS 10000U

extern int ethernet_input(struct packet_buf *packet);

static struct packet_buf *input_head;
static struct packet_buf *input_tail;
static unsigned input_count;
static struct thread *worker_thread;
static uint64_t worker_generation;
static struct net_stats network_stats;
static int network_stopping;
static struct spinlock input_lock;
static struct net_device *loopback_device;

static void worker_generation_advance_locked(void);
static int loopback_open(struct net_device *device);
static void loopback_close(struct net_device *device);
static int loopback_transmit(struct net_device *device, struct packet_buf *packet);
static int loopback_init(void);
static struct packet_buf *input_dequeue(void);
static unsigned poll_devices(void);
static int work_pending(void);
static void network_worker(void *argument);
#if CONFIG_KERN_NET_WIFI
static void wlan_retirement_worker(void *argument);
#endif

/*
 * The routing socket.
 *
 * route-socket.c is built with the IPv6 stack.  The declaration is weak so
 * that a kernel built without it links, and the test at its call is real:
 * such a kernel has no PF_ROUTE family.
 */
extern int route_socket_init(void) __attribute__((weak));

static const struct net_device_ops loopback_ops = {
    .open = loopback_open,
    .close = loopback_close,
    .transmit = loopback_transmit,
};

/*
 * Queues a received packet for the worker thread.
 *
 * The packet is consumed: dropped while the network is stopping or the
 * queue is full, otherwise queued and the worker woken.
 */
int
net_input_enqueue(
	struct net_device *device,
	struct packet_buf *packet)
{
	struct thread *worker;
	unsigned long irq;
	int was_empty;

	(void)device;

	/* Rejects a missing packet. */
	if (packet == NULL)
		return EINVAL;

	/* Drops the packet while stopping or when the queue is full. */
	irq = spin_lock_irqsave(&input_lock);

	if (network_stopping || input_count >= NET_INPUT_QUEUE_LIMIT) {
		network_stats.input_dropped++;
		spin_unlock_irqrestore(&input_lock, irq);
		packet_buf_free(packet);
		return ENOBUFS;
	}

	/* Appends the packet and publishes the new work. */
	was_empty = input_head == NULL;
	packet->next = NULL;
	if (input_tail != NULL)
		input_tail->next = packet;
	else
		input_head = packet;
	input_tail = packet;
	input_count++;
	worker_generation_advance_locked();
	worker = worker_thread;

	spin_unlock_irqrestore(&input_lock, irq);

	/*
	 * Wakes the worker outside the lock only when the queue was empty.
	 * The worker sleeps only under input_lock after observing
	 * input_head == NULL, so while the queue is non-empty it cannot
	 * sleep and drains every packet added after the empty transition.
	 */
	if (was_empty && worker != NULL)
		sched_wakeup(worker);

	/* Reports the queued packet. */
	return 0;
}

/*
 * Wakes the worker thread after a producer published new work.
 */
void
net_worker_wakeup(
	void)
{
	struct thread *worker;
	unsigned long irq;

	/* Publishes the work before waking the worker. */
	irq = spin_lock_irqsave(&input_lock);

	worker_generation_advance_locked();
	worker = worker_thread;

	spin_unlock_irqrestore(&input_lock, irq);

	if (worker != NULL)
		sched_wakeup(worker);
}

/*
 * Takes the oldest queued frame when it follows the one being received.
 *
 * GRO calls it from the worker, inside the input of the frame it merges
 * onto, so only frames that have already arrived are taken and none waits
 * for one.  The frame taken counts as input handled, as one the worker
 * dequeues does; NULL when the queue is empty or follows refuses it.
 */
struct packet_buf *
net_input_take_following(
	net_input_follows_fn follows,
	void *context)
{
	struct packet_buf *packet;
	unsigned long irq;
	int following;

	/* Asks about the head of the queue and unlinks it under the lock. */
	irq = spin_lock_irqsave(&input_lock);

	packet = input_head;
	following = 0;
	if (packet != NULL)
		following = follows(packet, context);

	/* Unlinks the head when it follows. */
	if (following) {
		input_head = packet->next;
		if (input_head == NULL)
			input_tail = NULL;

		/* Detaches the packet and takes it off the queue's count. */
		packet->next = NULL;
		if (input_count != 0)
			input_count--;

		/* Counts the packet as received. */
		network_stats.input_packets++;
	}

	spin_unlock_irqrestore(&input_lock, irq);

	/* The head of the queue does not follow, or there is none. */
	if (!following)
		return NULL;

	/* Succeeded: the frame, off the queue. */
	return packet;
}

/*
 * Initializes the network stack and starts the worker thread.
 *
 * The device registry, loopback device, socket families, and protocols
 * come up in dependency order; any failure is reported to the caller.
 */
int
net_init(
	void)
{
	struct thread *worker;
	unsigned long irq;
	int error;

	/* Brings up the packet pool, the devices, and the loopback device. */
	spin_init(&input_lock, LOCK_RANK_NETWORK, "network input");
	packet_buf_pool_init();
	reassembly_init();
	net_device_registry_init();
#if CONFIG_KERN_NET_WIFI
	wlan_core_init();
#endif
	error = loopback_init();
	if (error != 0)
		return error;

	/* Brings up the socket core, Ethernet, and the routing table. */
	socket_core_init();
	ethernet_init();
	route_init();

	/* Starts with an empty input queue and cleared statistics. */
	input_head = NULL;
	input_tail = NULL;
	input_count = 0;
	irq = spin_lock_irqsave(&input_lock);

	worker_thread = NULL;
	worker_generation = 1U;
	network_stopping = 0;
	kern_memset(&network_stats, 0, sizeof(network_stats));

	spin_unlock_irqrestore(&input_lock, irq);

	/* Registers the socket families and the protocols. */
	error = packet_socket_init();
	if (error != 0)
		return error;

	/* The routing socket, when the kernel has one. */
	if (route_socket_init != NULL) {
		error = route_socket_init();
		if (error != 0)
			return error;
	}

	error = unix_socket_init();
	if (error != 0)
		return error;
	error = inet_socket_init();
	if (error != 0)
		return error;
	error = arp_init();
	if (error != 0)
		return error;
	error = ipv4_init();
	if (error != 0)
		return error;
	error = icmp_init();
	if (error != 0)
		return error;
#if CONFIG_KERN_NET_IPV6
	error = ipv6_init();
	if (error != 0)
		return error;
#endif
	error = udp_init();
	if (error != 0)
		return error;
	error = tcp_init();
	if (error != 0)
		return error;

#if CONFIG_KERN_NET_WIFI
	/*
	 * Retirement may wait in a driver while the packet worker progresses.
	 * Create both threads before starting either.
	 */
	error = kthread_create(wlan_retirement_worker, NULL, SCHED_PRIORITY_DEFAULT,
	    &worker);
	if (error != 0)
		return error;
	error = kthread_create(network_worker, NULL, SCHED_PRIORITY_DEFAULT,
			       &worker_thread);
	if (error != 0) {
		(void)thread_abort_new(worker);
		return error;
	}

	thread_start(worker);
#else
	/* Creates the packet worker; a kernel without WLAN has no retirement thread. */
	error = kthread_create(network_worker, NULL, SCHED_PRIORITY_DEFAULT,
			       &worker_thread);
	if (error != 0)
		return error;

#endif
	irq = spin_lock_irqsave(&input_lock);

	worker = worker_thread;

	spin_unlock_irqrestore(&input_lock, irq);

	thread_start(worker);

	/* Reports the running network stack. */
	return 0;
}

/*
 * Stops the network before the kernel hands the machine back to a boot.
 *
 * Input is refused, every device and WLAN station is shut down behind a
 * retried barrier, and the queued packets are dropped.  The barriers are
 * retried for NET_SHUTDOWN_LIMIT_MS at most: a producer that never retires
 * would otherwise hold the shutdown, and the reboot after it, for ever.
 * ETIMEDOUT tells the caller the producers may still run, so the USB and
 * PCI teardown behind them must not run either.
 */
int
net_shutdown_for_boot(
	void)
{
	struct packet_buf *packet;
	unsigned long irq;
	uint64_t deadline;
	int error;
	int last_error;

	/* Refuses new input. */
	irq = spin_lock_irqsave(&input_lock);

	network_stopping = 1;

	spin_unlock_irqrestore(&input_lock, irq);

	/*
	 * USB and PCI teardown must not run past a failed network producer
	 * join.  Keep the checked barrier live until every admitted callback
	 * and radio producer has retired, or the limit passes.  Log only
	 * error transitions to avoid an unbounded shutdown-time diagnostic
	 * storm while a retry is still making progress.
	 */
	deadline = clock_ticks() + kern_ms_to_ticks(NET_SHUTDOWN_LIMIT_MS);
	last_error = 0;
	for (;;) {
		error = net_device_shutdown_all();
		if (error == 0)
			break;

		/* Reports a new kind of failure once. */
		if (error != last_error)
			kern_logf("net: shutdown barrier retry (%d)\n", error);
		last_error = error;

		/* A barrier that does not close in time is given up on. */
		if (clock_ticks() >= deadline) {
			kern_logf("net: the devices did not stop in %u ms (error %d)\n",
				  (unsigned)NET_SHUTDOWN_LIMIT_MS,
				  error);
			return ETIMEDOUT;
		}
		sched_yield();
	}

#if CONFIG_KERN_NET_WIFI
	/* Retires the WLAN stations behind the same limit. */
	last_error = 0;
	for (;;) {
		error = wlan_station_shutdown_all();
		if (error == 0)
			break;

		/* Reports a new kind of failure once. */
		if (error != last_error)
			kern_logf("net: WLAN shutdown barrier retry (%d)\n", error);
		last_error = error;

		/* A barrier that does not close in time is given up on. */
		if (clock_ticks() >= deadline) {
			kern_logf("net: the WLAN stations did not stop in %u ms (error %d)\n",
				  (unsigned)NET_SHUTDOWN_LIMIT_MS,
				  error);
			return ETIMEDOUT;
		}
		sched_yield();
	}

#endif

	/* Drops the queued packets. */
	for (;;) {
		packet = input_dequeue();
		if (packet == NULL)
			break;
		packet_buf_free(packet);
	}

	/* Succeeded: no network producer runs any more. */
	return 0;
}

/*
 * Copies the network statistics.
 */
void
net_get_stats(
	struct net_stats *stats)
{
	unsigned long irq;

	/* Ignores a missing result. */
	if (stats == NULL)
		return;

	/* Samples the statistics under the input lock. */
	irq = spin_lock_irqsave(&input_lock);

	*stats = network_stats;

	spin_unlock_irqrestore(&input_lock, irq);
}

/*
 * Takes a reference on the loopback device while it is live.
 *
 * A packet for one of this host's own addresses is sent round this device.
 * Reports NULL before the device exists or once it is going away; the
 * caller releases a reference it was given.
 */
struct net_device *
net_loopback_ref(void)
{
	struct net_device *device;
	int referenced;

	/* Reads the device, which net_init sets once. */
	device = loopback_device;
	if (device == NULL)
		return NULL;

	/* References it only while it is live. */
	referenced = net_device_ref_live(device);
	if (!referenced)
		return NULL;

	/* Succeeded: the caller now holds the loopback device. */
	return device;
}

#if CONFIG_KERN_NET_WIFI
/*
 * Runs the WLAN station retirement poll.
 *
 * A persistent bounded poll avoids lost wakeups and works while interfaces
 * are down.  Per-station backoff controls actual stop attempts; no packet
 * admission or network-worker callback is needed to make retirement
 * progress.
 */
static void
wlan_retirement_worker(void *argument)
{
	uint64_t now;
	uint64_t period;
	uint64_t deadline;

	(void)argument;
	for (;;) {
		/* Runs the retirements that are due. */
		wlan_retirement_run(clock_ticks());

		/* Sleeps a second, saturating at the end of the clock. */
		now = clock_ticks();
		period = kern_ms_to_ticks(1000U);
		deadline = UINT64_MAX;
		if (now < UINT64_MAX - period)
			deadline = now + period;
		sched_sleep(deadline);
	}
}
#endif

/* Advances the producer generation, skipping zero; the caller holds the lock. */
static void
worker_generation_advance_locked(
	void)
{
	worker_generation++;
	if (worker_generation == 0U)
		worker_generation++;
}

/* Brings the loopback device up by asserting its carrier. */
static int
loopback_open(
	struct net_device *device)
{
	int error;

	/* Reports the carrier change. */
	error = net_device_set_carrier(device, 1);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes the loopback device down by dropping its carrier. */
static void
loopback_close(
	struct net_device *device)
{
	(void)net_device_set_carrier(device, 0);
}

/*
 * Receives a transmitted packet straight back on the loopback device.
 *
 * The packet never leaves this host's memory, so nothing can damage it on
 * the way.  A segment that left its checksums to the device is received as
 * one whose checksums were found right, and nobody computes them.
 */
static int
loopback_transmit(
	struct net_device *device,
	struct packet_buf *packet)
{
	uint32_t left;

	/* The TCP checksum left to the device, with the IPv4 header's. */
	left = PACKET_BUF_TX_CSUM_IPV4 | PACKET_BUF_TX_CSUM_TCP;
	if ((packet->flags & left) == left) {
		packet->flags &= ~left;
		packet->flags |= PACKET_BUF_RX_CSUM_IPV4 | PACKET_BUF_RX_CSUM_L4;
	}

	/* Received. */
	net_device_receive(device, packet);

	/* Reports the transmitted packet. */
	return 0;
}

/* Creates and registers the loopback device lo0. */
static int
loopback_init(
	void)
{
	int error;

	/* Describes the device. */
	loopback_device = net_device_alloc();
	if (loopback_device == NULL)
		return ENOMEM;
	kern_strcpy(loopback_device->name, "lo0");
	loopback_device->mtu = 65535;
	loopback_device->hwaddr_len = 6;
	loopback_device->hwaddr[5] = 1;
	loopback_device->flags = NET_DEVICE_LOOPBACK;
	loopback_device->capabilities |= NET_DEVICE_CAP_TX_CSUM_IPV4_TCP;
	loopback_device->ops = &loopback_ops;

	/* Registers it, destroying it again on failure. */
	error = net_device_create(loopback_device);
	if (error != 0) {
		net_device_destroy(loopback_device);
		loopback_device = NULL;
	}

	/* Reports why the registration failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes the oldest queued packet, or none. */
static struct packet_buf *
input_dequeue(
	void)
{
	struct packet_buf *packet;
	unsigned long irq;

	/* Unlinks the head of the queue under the lock. */
	irq = spin_lock_irqsave(&input_lock);

	packet = input_head;
	if (packet != NULL) {
		input_head = packet->next;
		if (input_head == NULL)
			input_tail = NULL;
		packet->next = NULL;
		if (input_count != 0)
			input_count--;
		network_stats.input_packets++;
	}

	spin_unlock_irqrestore(&input_lock, irq);

	/* Reports the packet, or none. */
	return packet;
}

/* Polls every device within the work budget and counts the packets. */
static unsigned
poll_devices(
	void)
{
	struct net_device *device;
	unsigned total;
	unsigned index;
	unsigned count;
	int wanted;

	total = 0;

	/* Polls the devices in registry order until the budget is spent or none waits. */
	for (index = 0; total < NET_WORK_BUDGET; index++) {
		/* The devices left have asked for none. */
		wanted = net_device_poll_wanted();
		if (wanted == 0)
			break;

		/* The next device. */
		device = net_device_at_ref(index);
		if (device == NULL)
			break;
		count = net_device_poll(device, NET_POLL_BUDGET);
		total += count;
		net_device_release(device);
	}

	/* Reports the packets handled. */
	return total;
}

/* Tests whether the worker has queued packets, device polls, or WLAN work. */
static int
work_pending(
	void)
{
	struct net_device *device;
	unsigned index;
	unsigned long irq;
	int pending;
	int wanted;

	/* Queued input is work. */
	irq = spin_lock_irqsave(&input_lock);

	pending = input_head != NULL;

	spin_unlock_irqrestore(&input_lock, irq);

	if (pending)
		return 1;

	/* A pass of the TCP timers asked for is work. */
	if (tcp_timer_pass_wanted())
		return 1;

	/* A device with a pending poll is work; none has one when the count says so. */
	for (index = 0;; index++) {
		wanted = net_device_poll_wanted();
		if (wanted == 0)
			break;

		device = net_device_at_ref(index);
		if (device == NULL)
			break;
		if (net_device_poll_pending(device)) {
			net_device_release(device);
			return 1;
		}

		net_device_release(device);
	}

#if CONFIG_KERN_NET_WIFI
	/* Otherwise the WLAN layer decides. */
	pending = wlan_work_pending();

	/* Reports the WLAN answer. */
	return pending;
#else
	/* Without WLAN nothing else is work. */
	return 0;
#endif
}

/* Runs the network worker: timers, device polls, and queued input. */
static void
network_worker(
	void *argument)
{
	struct packet_buf *packet;
	unsigned work;
	unsigned long irq;
	unsigned long sleep_irq;
	uint64_t deadline;
	uint64_t ticks;
	uint64_t now_ms;
	uint64_t fragment_ms;
	uint64_t fragment_deadline;
#if CONFIG_KERN_NET_WIFI
	uint64_t wlan_deadline;
#endif
#if CONFIG_KERN_NET_IPV6
	uint64_t ipv6_deadline;
#endif
	uint64_t observed;
	int error;

	(void)argument;

	/* Works until the budget is spent, then sleeps until the next event. */
	for (;;) {
		/* Runs the timers and polls the devices. */
		tcp_timer_run();
		ticks = clock_ticks();
		now_ms = kern_ticks_to_ms(ticks);
		reassembly_timer_run(now_ms);
#if CONFIG_KERN_NET_IPV6
		ipv6_timer_run();
#endif
#if CONFIG_KERN_NET_WIFI
		wlan_timer_run(clock_ticks());
#endif
		work = poll_devices();

		/* Handles queued input within the remaining budget. */
		while (work < NET_WORK_BUDGET) {
			packet = input_dequeue();
			if (packet == NULL)
				break;
			error = ethernet_input(packet);
			if (error != 0) {
				irq = spin_lock_irqsave(&input_lock);
				network_stats.input_errors++;
				spin_unlock_irqrestore(&input_lock, irq);
			}
			work++;
		}

		/* The acknowledgements TCP delayed for the end of the batch. */
		tcp_ack_flush();

		/* Yields between full budgets while work remains. */
		if (work >= NET_WORK_BUDGET && work_pending()) {
			sched_yield();
			continue;
		}

		if (work_pending())
			continue;

		/*
		 * Observes the producer generation before sampling deadlines.
		 * If a producer publishes a new timer without immediate work
		 * after this point, the final generation comparison prevents
		 * sleeping on the older deadline.
		 */
		sleep_irq = spin_lock_irqsave(&input_lock);
		observed = worker_generation;
		spin_unlock_irqrestore(&input_lock, sleep_irq);
		deadline = tcp_timer_next_deadline();

		/* The datagrams being reassembled run out in milliseconds; the sleep is in ticks. */
		fragment_ms = reassembly_deadline();
		if (fragment_ms != 0) {
			fragment_deadline = kern_ms_to_ticks(fragment_ms);
			if (deadline == 0 || fragment_deadline < deadline)
				deadline = fragment_deadline;
		}

#if CONFIG_KERN_NET_IPV6
		ipv6_deadline = ipv6_timer_next_deadline();
		if (ipv6_deadline != 0 &&
		    (deadline == 0 || ipv6_deadline < deadline))
			deadline = ipv6_deadline;
#endif
#if CONFIG_KERN_NET_WIFI
		wlan_deadline = wlan_timer_next_deadline();
		if (wlan_deadline != 0 &&
		    (deadline == 0 || wlan_deadline < deadline))
			deadline = wlan_deadline;
#endif

		/*
		 * Every producer advances this generation while holding
		 * input_lock before waking us.  The final comparison and
		 * sched_sleep_locked() form one atomic handoff: an SMP producer
		 * can no longer wake a still-RUNNING worker and then have that
		 * worker publish THREAD_SLEEPING after the wake was lost.
		 */
		if (!work_pending()) {
			sleep_irq = spin_lock_irqsave(&input_lock);
			if (observed == worker_generation && input_head == NULL)
				sched_sleep_locked(deadline, &input_lock);
			spin_unlock_irqrestore(&input_lock, sleep_irq);
		}
	}
}
