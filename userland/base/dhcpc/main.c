/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD dhcpc userland command.
 */

#include "userland/base/dhcpc/inet6.h"
#include "userland/base/net/dhcp.h"
#include "userland/base/net/netutil.h"
#include "userland/base/net/resolvconf.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <net/route.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define CARRIER_POLL_INTERVAL_US 10000U

/*
 * How long a refresh waits for its first answer before sending again, and
 * the longest it waits between sends (RFC 2131 section 4.1 doubles the wait
 * from 4 s to 64 s; a refresh is bounded by -t, so it stops doubling early).
 */
#define REFRESH_FIRST_WAIT_US 2000000ULL
#define REFRESH_LONGEST_WAIT_US 8000000ULL

/* The resolver file dhcpc writes. */
#define RESOLVER_PATH "/etc/resolv.conf"

/*
 * What one run of dhcpc does with an interface's IPv4 lease.  Only the
 * first obtains a lease from nothing; the others start from the lease the
 * interface's record holds (RFC 2131 section 4.4.5 and 3.2).
 */
enum dhcpc_mode {
	/* Discovers a server and takes the lease it offers (INIT). */
	DHCPC_OBTAIN,

	/* Asks the lease's server to extend it, unicast (RENEWING). */
	DHCPC_RENEW,

	/* Asks any server to extend it, broadcast (REBINDING). */
	DHCPC_REBIND,

	/* Asks for the recorded address again after the link moved (INIT-REBOOT). */
	DHCPC_VERIFY,

	/* Takes off what an ended lease configured, and forgets it. */
	DHCPC_EXPIRE
};

/* An interface's IPv4 configuration as found, to put back on failure. */
struct snapshot {
	int flags;
	struct in_addr address, mask, broadcast;
};

/*
 * What a refresh was asked: the interface, the mode, whether to leave the
 * interface alone (-k: its owner changes it), the seconds the caller knows
 * the lease still has (-l, 0 when not said), and the time it may take.
 */
struct refresh_request {
	const char *interface;
	enum dhcpc_mode mode;
	int keep;
	uint32_t left;
	uint32_t timeout_seconds;
	int verbose;
};

/*
 * Set by SIGALRM at the run's timeout, and by SIGTERM when the run is
 * asked to stop: every wait ends and the run gives up as at its timeout.
 */
static volatile sig_atomic_t timed_out;

/*
 * Buffers for reading and writing /etc/resolv.conf when a lease is applied
 * or released.  They live at file scope because dhcpc runs single-threaded
 * and avoids putting 17 KiB of resolver buffers on the stack.
 */
static char resolver_input[RESOLVCONF_FILE_MAX];
static char resolver_output[RESOLVCONF_FILE_MAX + 1024U];

/* Whether /etc/resolv.conf is left alone (-n); set while the options are read. */
static int resolver_untouched;

static void report_event(const char *format, ...);
static void report_failure(const char *format, ...);
static void report_message(int descriptor, const char *format, va_list arguments);
static int usage(void);
static int select_interface(int descriptor, char name[IFNAMSIZ]);
static int if_request(int descriptor, const char *name, unsigned long command, struct ifreq *request);
static int prepare_interface(int descriptor, const char *name, uint64_t deadline, struct snapshot *saved, int *rollback_error);
static int snapshot_interface(int descriptor, const char *name, struct snapshot *saved);
static int get_address(int descriptor, const char *name, unsigned long command, struct in_addr *address);
static int wait_for_carrier(int descriptor, const char *name, uint64_t deadline);
static int set_address(int descriptor, const char *name, unsigned long command, struct in_addr address);
static int restore_interface(int descriptor, const char *name, const struct snapshot *saved);
static int find_interface_default(int descriptor, uint32_t ifindex, struct rtentry *saved);
static int delete_interface_default(int descriptor, uint32_t ifindex);
static uint32_t transaction_id(const uint8_t mac[6]);
static int deadline_check(uint64_t deadline);
static int set_receive_deadline(int descriptor, uint64_t deadline);
static void sockaddr_value(struct sockaddr *address, uint32_t value);
static int resolver_read(char *buffer, size_t capacity, size_t *length);
static int resolver_replace(const char *text, size_t length);
static int write_resolver(const char *interface, const struct dhcp_lease *after);
static void install_timeout_signals(void);
static void timeout_handler(int signal_number);
static int obtain_lease(const char *interface, uint32_t timeout_seconds, int verbose);
static int refresh_lease(const struct refresh_request *request);
static int refresh_exchange(const struct refresh_request *request, const struct dhcp_lease *recorded, const uint8_t mac[6], uint64_t deadline, struct dhcp_lease *answer);
static int receive_answer(int descriptor, uint32_t xid, const uint8_t mac[6], uint64_t until, struct dhcp_lease *answer);
static int lease_clock_state(const struct refresh_request *request, const struct dhcp_lease *recorded, uint64_t obtained);
static int apply_lease(int descriptor, const char *interface, uint32_t ifindex, const struct dhcp_lease *before, const struct dhcp_lease *after, int held);
static void release_lease(int descriptor, const char *interface, uint32_t ifindex, const struct dhcp_lease *recorded);
static void record_lease(const char *interface, const struct dhcp_lease *lease);

/*
 * Runs the dhcpc command.
 *
 * Without a mode it obtains a lease.  -R, -B and -V refresh the lease the
 * interface's record holds, and -X takes off what an ended one configured;
 * networkd runs them as the lease's times come (RFC 2131 section 4.4.5).
 * A refresh exits 0 when the lease was extended as it was,
 * DHCP_EXIT_CHANGED when the server changed the configuration (applied
 * unless -k), DHCP_EXIT_LOST when the lease is gone (refused, ended, or not
 * recorded; taken off unless -k), and 1 when no server answered, the
 * interface left as it was.
 */
int
main(
	int argc,
	char **argv)
{
	struct refresh_request refresh;
	char interface[IFNAMSIZ] = {0};
	enum dhcpc_mode mode;
	unsigned long v;
	char *end;
	uint32_t timeout_seconds;
	uint32_t left;
	unsigned inet6_mode;
	int control, verbose, arg;
	int inet6, inet6_only, resolver;
	int keep, left_given, modes;
	int status;
	int failed;

	timeout_seconds = 15;
	verbose = 0;
	inet6 = 0;
	inet6_only = 0;
	inet6_mode = DHCPC_INET6_LEASE;
	resolver = 1;
	mode = DHCPC_OBTAIN;
	modes = 0;
	keep = 0;
	left = 0;
	left_given = 0;
	arg = 1;

	/*
	 * A reader of the messages that went away does not end a transaction
	 * half done: networkd may stop while its dhcpc configures an interface.
	 */
	(void)signal(SIGPIPE, SIG_IGN);

	/* Takes each option in turn. */
	while (arg < argc && argv[arg][0] == '-') {
		if (strcmp(argv[arg], "-v") == 0) {
			verbose = 1;
			arg++;
		} else if (strcmp(argv[arg], "-6") == 0) {
			/* DHCPv6: -i only the information. */
			inet6 = 1;
			arg++;
		} else if (strcmp(argv[arg], "-i") == 0) {
			inet6_only = 1;
			inet6_mode = DHCPC_INET6_INFORMATION;
			arg++;
		} else if (strcmp(argv[arg], "-r") == 0) {
			/* DHCPv6: -r gives the lease back, -D declines its address. */
			inet6_only = 1;
			inet6_mode = DHCPC_INET6_RELEASE;
			arg++;
		} else if (strcmp(argv[arg], "-D") == 0) {
			inet6_only = 1;
			inet6_mode = DHCPC_INET6_DECLINE;
			arg++;
		} else if (strcmp(argv[arg], "-n") == 0) {
			/* Either protocol: what the server gives the resolver is recorded but not put in. */
			resolver = 0;
			resolver_untouched = 1;
			arg++;
		} else if (strcmp(argv[arg], "-R") == 0) {
			/* IPv4: the recorded lease renewed with its server. */
			mode = DHCPC_RENEW;
			modes++;
			arg++;
		} else if (strcmp(argv[arg], "-B") == 0) {
			/* IPv4: the recorded lease rebound with any server. */
			mode = DHCPC_REBIND;
			modes++;
			arg++;
		} else if (strcmp(argv[arg], "-V") == 0) {
			/* IPv4: the recorded address asked for again. */
			mode = DHCPC_VERIFY;
			modes++;
			arg++;
		} else if (strcmp(argv[arg], "-X") == 0) {
			/* IPv4: what the ended lease configured taken off. */
			mode = DHCPC_EXPIRE;
			modes++;
			arg++;
		} else if (strcmp(argv[arg], "-k") == 0) {
			/* IPv4: the interface left to its owner, the outcome only reported. */
			keep = 1;
			arg++;
		} else if (strcmp(argv[arg], "-l") == 0 && arg + 1 < argc) {
			/* IPv4: the seconds the caller knows the lease still has. */
			v = strtoul(argv[arg + 1], &end, 10);
			if (*end != '\0' || v == 0 || v > DHCP_INFINITE) {
				status = usage();
				return status;
			}
			left = (uint32_t)v;
			left_given = 1;
			arg += 2;
		} else if (strcmp(argv[arg], "-t") == 0 && arg + 1 < argc) {
			v = strtoul(argv[arg + 1], &end, 10);

			/* Refuses a timeout of nothing, or of more than an hour. */
			if (*end != '\0' || v == 0 || v > 3600U) {
				status = usage();
				return status;
			}
			timeout_seconds = (uint32_t)v;
			arg += 2;
		} else {
			status = usage();
			return status;
		}
	}

	/* Refuses DHCPv6's options without -6, and IPv4's modes with it. */
	if (arg + 1 < argc || (!inet6 && inet6_only)) {
		status = usage();
		return status;
	}
	if (inet6 && (modes != 0 || keep || left_given)) {
		status = usage();
		return status;
	}

	/* Refuses two modes, -k without a refresh, and -l but with -V. */
	if (modes > 1 ||
	    (keep && (mode == DHCPC_OBTAIN || mode == DHCPC_EXPIRE)) ||
	    (left_given && mode != DHCPC_VERIFY)) {
		status = usage();
		return status;
	}

	/* Takes the interface named, which must fit an interface name. */
	if (arg < argc) {
		if (strlen(argv[arg]) >= IFNAMSIZ) {
			status = usage();
			return status;
		}
		strcpy(interface, argv[arg]);
	}

	/* Chooses the one broadcast interface when none was named. */
	control = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (control < 0) {
		report_failure("dhcpc: socket: %s\n", strerror(errno));
		return 1;
	}
	failed = 0;
	if (interface[0] == '\0')
		failed = select_interface(control, interface);
	if (failed != 0) {
		report_failure("dhcpc: select interface: %s\n", strerror(errno));
		close(control);
		return 1;
	}
	close(control);

	/* DHCPv6 is done apart. */
	if (inet6) {
		status = dhcpc_inet6(interface, inet6_mode, resolver, timeout_seconds, verbose);
		return status;
	}

	/* Refreshes, or takes off, the lease the interface's record holds. */
	if (mode != DHCPC_OBTAIN) {
		refresh.interface = interface;
		refresh.mode = mode;
		refresh.keep = keep;
		refresh.left = left;
		refresh.timeout_seconds = timeout_seconds;
		refresh.verbose = verbose;
		status = refresh_lease(&refresh);
		return status;
	}

	/* Obtains a lease from nothing. */
	status = obtain_lease(interface, timeout_seconds, verbose);

	/* Reports whether the interface holds a lease now. */
	return status;
}

/*
 * Obtains a lease from nothing (INIT, RFC 2131 section 4.4.1): the
 * interface's address is cleared while it asks, and put back as it was
 * found when no lease is had.  A lease had is recorded for its refreshes.
 */
static int
obtain_lease(
	const char *interface,
	uint32_t timeout_seconds,
	int verbose)
{
	int saved_errno;
	socklen_t slen_local;
	ssize_t count_local;
	socklen_t slen_local1;
	ssize_t count_local2;
	struct in_addr value_local;
	int enabled;
	struct rtentry route;
	unsigned prefix;
	unsigned i;
	int error;
	struct snapshot saved;
	struct rtentry previous_default;
	struct ifreq request;
	struct sockaddr_in client, server, source;
	struct dhcp_lease offer, lease;
	uint8_t packet[600], mac[6];
	char text[16];
	uint32_t xid, ifindex;
	uint64_t deadline;
	size_t packet_length;
	const char *failure_stage;
	int control, socket_, got_offer;
	int got_ack, interface_prepared;
	int previous_default_present, route_prepared, rollback_error;

	failure_stage = "interface";
	socket_ = -1;
	got_offer = 0;
	got_ack = 0;
	interface_prepared = 0;
	previous_default_present = 0;
	route_prepared = 0;
	rollback_error = 0;
	ifindex = 0;

	/* A socket for the interface's requests. */
	control = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (control < 0) {
		report_failure("dhcpc: socket: %s\n", strerror(errno));
		return 1;
	}

	memset(&previous_default, 0, sizeof(previous_default));
	deadline =
	    netutil_monotonic_us() + (uint64_t)timeout_seconds * 1000000U;
	timed_out = 0;

	/*
	 * Being asked to stop ends the transaction as its timeout does: the
	 * interface is put back as it was found.  networkd asks so when a
	 * request takes over the interface its policy is configuring, and a
	 * kill that left the address cleared mid-transaction would leave the
	 * interface as neither had it (BUG-298).
	 */
	install_timeout_signals();
	(void)alarm(timeout_seconds);
	failure_stage = "carrier";

	/* Handles an operation failure. */
	if (prepare_interface(control, interface, deadline, &saved,
	    &rollback_error) != 0)
		goto fail;
	interface_prepared = 1;
	failure_stage = "identity";

	/* Handles a failed if request operation. */
	if (if_request(control, interface, SIOCGIFHWADDR, &request) != 0 ||
	    netutil_ifindex(control, interface, &ifindex) != 0)
		goto fail;
	memcpy(mac, request.ifr_hwaddr, sizeof(mac));
	failure_stage = "route";
	previous_default_present =
	    find_interface_default(control, ifindex, &previous_default);

	/* Handles the previous default present condition. */
	if (previous_default_present < 0)
		goto fail;
	route_prepared = 1;

	/* Handles a failed delete interface default operation. */
	if (delete_interface_default(control, ifindex) != 0)
		goto fail;
	failure_stage = "socket";
	socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

	/* Handles the socket condition. */
	if (socket_ < 0)
		goto fail;

	enabled = 1;

	/* Handles a failed setsockopt operation. */
	if (setsockopt(socket_, SOL_SOCKET, SO_BINDTODEVICE, interface,
		       (socklen_t)strlen(interface) + 1U) != 0 ||
	    setsockopt(socket_, SOL_SOCKET, SO_BROADCAST, &enabled,
		       sizeof(enabled)) != 0)
		goto socket_fail;
	memset(&client, 0, sizeof(client));
	client.sin_family = AF_INET;
	client.sin_port = htons(68);
	client.sin_addr.s_addr = INADDR_ANY;

	/* Handles a failed bind operation. */
	if (bind(socket_, (struct sockaddr *)&client, sizeof(client)) != 0)
		goto socket_fail;
	memset(&server, 0, sizeof(server));

	/* Continue while the operation condition remains true. */
	server.sin_family = AF_INET;
	server.sin_port = htons(67);
	server.sin_addr.s_addr = INADDR_BROADCAST;
	xid = transaction_id(mac);
	failure_stage = "offer";
	while (!timed_out && netutil_monotonic_us() < deadline && !got_offer) {
		/* Handles a failed deadline check operation. */
		if (deadline_check(deadline) != 0 ||
		    dhcp_build(packet, sizeof(packet), &packet_length,
			       DHCP_DISCOVER, xid, mac, 0, 0) != 0 ||
		    sendto(socket_, packet, packet_length, 0,
			   (struct sockaddr *)&server, sizeof(server)) < 0)
			goto socket_fail;

		/* Handles the verbose condition. */
		if (verbose)
			report_event("dhcpc: %s: broadcasting discover\n", interface);

		/* Continue until the operation reaches a terminal state. */
		for (;;) {
			slen_local = sizeof(source);

			/* Handles a failed set receive deadline operation. */
			if (set_receive_deadline(socket_, deadline) != 0)
				goto socket_fail;
			count_local = recvfrom(socket_, packet, sizeof(packet), 0,
				     (struct sockaddr *)&source, &slen_local);

			/* Handles the reported system error. */
			if (count_local < 0 &&
			    (errno == EAGAIN || errno == EWOULDBLOCK ||
			     errno == EINTR))
				break;

			/* Handles the count local condition. */
			if (count_local < 0)
				goto socket_fail;

			/* Handles a failed htons operation. */
			if (source.sin_port == htons(67) &&
			    dhcp_parse(packet, (size_t)count_local, xid, mac,
				       &offer) == 0 &&
			    offer.message_type == DHCP_OFFER &&
			    offer.server_identifier != 0) {
				got_offer = 1;
				break;
			}
		}
	}

	/* Handles the got offer condition. */
	if (!got_offer) {
		errno = ETIMEDOUT;
		goto socket_fail;
	}
	/* Only the first validated, selected OFFER reaches this point. */
	value_local.s_addr = offer.address;
	inet_ntop(AF_INET, &value_local, text, sizeof(text));
	{
		char server_text[16];

		value_local.s_addr = offer.server_identifier;
		inet_ntop(AF_INET, &value_local, server_text, sizeof(server_text));
		report_event("dhcpc: %s: offered %s by %s\n",
		    interface, text, server_text);
	}

	/* Continue while the operation condition remains true. */
	failure_stage = "ack";
	while (!timed_out && netutil_monotonic_us() < deadline && !got_ack) {
		/* Handles a failed deadline check operation. */
		if (deadline_check(deadline) != 0 ||
		    dhcp_build(packet, sizeof(packet), &packet_length,
			       DHCP_REQUEST, xid, mac, offer.address,
			       offer.server_identifier) != 0 ||
		    sendto(socket_, packet, packet_length, 0,
			   (struct sockaddr *)&server, sizeof(server)) < 0)
			goto socket_fail;

		/* Continue until the operation reaches a terminal state. */
		for (;;) {
			slen_local1 = sizeof(source);

			/* Handles a failed set receive deadline operation. */
			if (set_receive_deadline(socket_, deadline) != 0)
				goto socket_fail;
			count_local2 = recvfrom(socket_, packet, sizeof(packet), 0,
				     (struct sockaddr *)&source, &slen_local1);

			/* Handles the reported system error. */
			if (count_local2 < 0 &&
			    (errno == EAGAIN || errno == EWOULDBLOCK ||
			     errno == EINTR))
				break;

			/* Handles the count local2 condition. */
			if (count_local2 < 0)
				goto socket_fail;

			/* Handles a failed htons operation. */
			if (source.sin_port == htons(67) &&
			    dhcp_parse(packet, (size_t)count_local2, xid, mac,
				       &lease) == 0) {
				/* Handles the lease condition. */
				if (lease.message_type == DHCP_NAK) {
					errno = EACCES;
					goto socket_fail;
				}

				/* Handles the lease condition. */
				if (lease.message_type == DHCP_ACK &&
				    lease.netmask != 0 &&
				    lease.server_identifier ==
					offer.server_identifier) {
					got_ack = 1;
					break;
				}
			}
		}
	}

	/* Handles the got ack condition. */
	if (!got_ack) {
		errno = ETIMEDOUT;
		goto socket_fail;
	}
	failure_stage = "configuration";

	value_local.s_addr = lease.netmask;

	/* Handles a failed set address operation. */
	if (set_address(control, interface, SIOCSIFNETMASK, value_local) != 0)
		goto socket_fail;
	value_local.s_addr = lease.broadcast;

	/* Handles a failed set address operation. */
	if (set_address(control, interface, SIOCSIFBRDADDR, value_local) != 0)
		goto socket_fail;
	value_local.s_addr = lease.address;

	/* Handles a failed set address operation. */
	if (set_address(control, interface, SIOCSIFADDR, value_local) != 0)
		goto socket_fail;
	failure_stage = "route";

	/* Handles the lease condition. */
	if (lease.router_count != 0) {
		memset(&route, 0, sizeof(route));
		route.rt_flags = RTF_UP | RTF_GATEWAY | RTF_DYNAMIC;
		route.rt_ifindex = ifindex;
		sockaddr_value(&route.rt_dst, 0);
		sockaddr_value(&route.rt_genmask, 0);
		sockaddr_value(&route.rt_gateway, lease.routers[0]);

		/* Handles a failed ioctl operation. */
		if (ioctl(control, SIOCADDRT, &route) != 0)
			goto socket_fail;
	}
	prefix = 0;
		value_local.s_addr = lease.netmask;
		netutil_mask_prefix(value_local, &prefix);
		value_local.s_addr = lease.address;
		inet_ntop(AF_INET, &value_local, text, sizeof(text));
	report_event("dhcpc: %s: address %s/%u\n", interface, text, prefix);

	/* Handles the lease condition. */
	if (lease.router_count != 0) {
		value_local.s_addr = lease.routers[0];
		inet_ntop(AF_INET, &value_local, text, sizeof(text));
		report_event("dhcpc: %s: default route %s\n", interface, text);
	}

	/* Reports the DNS servers and search list learned from the lease. */
	if (lease.dns_count != 0) {
		/* Process each remaining element. */
		for (i = 0; i < lease.dns_count; i++) {
			value_local.s_addr = lease.dns_servers[i];
			inet_ntop(AF_INET, &value_local, text, sizeof(text));
			report_event("dhcpc: %s: dns %s\n", interface, text);
		}
	}
	if (lease.search[0] != '\0')
		report_event("dhcpc: %s: search %s\n", interface, lease.search);

	/*
	 * A resolver file that cannot be written is not a DHCP failure:
	 * the server answered and the address, the route and the lease
	 * record are what the interface needs.  The address is kept and
	 * the failure is only said, on the standard error for whoever ran
	 * dhcpc.
	 */
	if (write_resolver(interface, &lease) != 0) {
		report_failure(
		    "dhcpc: %s: warning: /etc/resolv.conf could not be written: %s; the lease is kept\n",
		    interface, strerror(errno));
	}
	report_event("dhcpc: %s: lease %u seconds\n", interface, lease.lease_time);

	/* Keeps the lease for its renewal; one not kept is still had. */
	record_lease(interface, &lease);

	/* ACK alone is insufficient: address, route and resolver are now committed. */
	value_local.s_addr = lease.address;
	inet_ntop(AF_INET, &value_local, text, sizeof(text));
	report_event("dhcpc: %s: bound %s/%u lease %u seconds\n",
	    interface, text, prefix, lease.lease_time);
	(void)alarm(0);
	close(socket_);
	close(control);

	/* Reports successful completion. */
	return 0;
socket_fail:
fail:
				saved_errno = errno != 0 ? errno : EIO;

	(void)alarm(0);

	/* Handles the socket condition. */
	if (socket_ >= 0)
		close(socket_);

	/* Handles the route prepared condition. */
	if (route_prepared) {
		/* Handles an operation failure. */
		if (delete_interface_default(control, ifindex) != 0 &&
		    rollback_error == 0)
			rollback_error = errno;

		/* Handles an operation failure. */
		if (previous_default_present > 0 &&
		    ioctl(control, SIOCADDRT, &previous_default) != 0 &&
		    rollback_error == 0)
			rollback_error = errno;
	}

	/* Handles an operation failure. */
	if (interface_prepared &&
	    restore_interface(control, interface, &saved) != 0 &&
	    rollback_error == 0)
		rollback_error = errno;

	/*
	 * The stage the transaction failed at goes to the standard error too,
	 * so that whoever ran it (networkd, for `net dhcp' and its own
	 * configuring) can say why, not only that it failed (BUG-293).
	 */
	report_failure("dhcpc: %s: %s: %s\n", interface, failure_stage,
	       strerror(saved_errno));

	/* Handles an operation failure. */
	if (rollback_error != 0) {
		error = rollback_error;
		report_failure("dhcpc: %s: rollback: %s\n", interface,
		       strerror(error));
	}
	close(control);
	errno = saved_errno;

	/* Reports operation failure. */
	return 1;
}

/*
 * Refreshes, or takes off, the lease an interface's record holds.
 *
 * RENEWING asks the lease's server unicast, REBINDING asks any server by
 * broadcast, and INIT-REBOOT asks for the recorded address again after the
 * link moved (RFC 2131 sections 4.4.5 and 3.2).  While it asks, the
 * interface keeps its address and goes on carrying traffic.  An ACK
 * extends the lease and applies what it changed; a NAK, or a lease the
 * clock says has ended, takes the configuration off and forgets the
 * record.  Returns the exit status main describes.
 */
static int
refresh_lease(
	const struct refresh_request *request)
{
	struct dhcp_lease recorded;
	struct dhcp_lease answer;
	struct ifreq hardware;
	struct in_addr current;
	uint8_t mac[6];
	uint64_t obtained;
	uint64_t deadline;
	uint32_t ifindex;
	const char *interface;
	const char *what;
	int control;
	int failed;
	int clock_state;
	int answered;
	int same;
	int held;

	interface = request->interface;

	/* A socket for the interface's requests. */
	control = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (control < 0) {
		report_failure("dhcpc: socket: %s\n", strerror(errno));
		return 1;
	}

	/* The interface's index, for its routes. */
	failed = netutil_ifindex(control, interface, &ifindex);
	if (failed != 0) {
		report_failure("dhcpc: %s: identity: %s\n", interface, strerror(errno));
		close(control);
		return 1;
	}

	/* The lease to refresh; without one there is nothing to refresh or take off. */
	failed = dhcp_record_read(interface, &recorded, &obtained);
	if (failed != 0) {
		report_failure("dhcpc: %s: no lease recorded: %s\n", interface, strerror(errno));
		close(control);
		return DHCP_EXIT_LOST;
	}

	/* Whether the interface still holds the recorded address. */
	held = 0;
	failed = get_address(control, interface, SIOCGIFADDR, &current);
	if (failed == 0 && current.s_addr == recorded.address)
		held = 1;

	/* An ended lease's configuration is taken off, and the lease forgotten. */
	if (request->mode == DHCPC_EXPIRE) {
		release_lease(control, interface, ifindex, &recorded);
		(void)dhcp_record_forget(interface);
		report_event("dhcpc: %s: lease ended; address withdrawn\n", interface);
		close(control);
		return 0;
	}

	/*
	 * A lease the clock says has ended is not asked for again (INIT-REBOOT
	 * only asks for one still valid); while renewing or rebinding the
	 * caller's own clock decides, so only the verification reads the record.
	 */
	clock_state = 1;
	if (request->mode == DHCPC_VERIFY)
		clock_state = lease_clock_state(request, &recorded, obtained);
	if (clock_state < 0) {
		report_event("dhcpc: %s: recorded lease has ended\n", interface);
		if (!request->keep)
			release_lease(control, interface, ifindex, &recorded);
		(void)dhcp_record_forget(interface);
		close(control);
		return DHCP_EXIT_LOST;
	}

	/* An address taken off meanwhile cannot be renewed: the lease is gone. */
	if (!held && request->mode != DHCPC_VERIFY) {
		report_event("dhcpc: %s: leased address no longer held\n", interface);
		if (!request->keep)
			release_lease(control, interface, ifindex, &recorded);
		(void)dhcp_record_forget(interface);
		close(control);
		return DHCP_EXIT_LOST;
	}

	/* The client's hardware address, which names it to the server. */
	failed = if_request(control, interface, SIOCGIFHWADDR, &hardware);
	if (failed != 0) {
		report_failure("dhcpc: %s: identity: %s\n", interface, strerror(errno));
		close(control);
		return 1;
	}
	memcpy(mac, hardware.ifr_hwaddr, sizeof(mac));

	/* Bounds the run by its timeout, and lets SIGTERM end it the same way. */
	deadline = netutil_monotonic_us() +
	    (uint64_t)request->timeout_seconds * 1000000U;
	timed_out = 0;
	install_timeout_signals();
	(void)alarm(request->timeout_seconds);

	/* Asks, and waits for an ACK or a NAK. */
	answered = refresh_exchange(request, &recorded, mac, deadline, &answer);
	(void)alarm(0);

	/*
	 * No answer leaves the interface as it is: the lease is used for the
	 * rest of its time and refreshed again later (RFC 2131 sections 4.4.5
	 * and 3.2).  An INIT-REBOOT whose lease the clock could not vouch for
	 * is not kept on silence: the link may be another network now.
	 */
	if (answered <= 0) {
		if (request->mode == DHCPC_VERIFY && clock_state == 0 && held) {
			report_event("dhcpc: %s: no answer, and the lease cannot be timed; address withdrawn\n",
			    interface);
			if (!request->keep)
				release_lease(control, interface, ifindex, &recorded);
			(void)dhcp_record_forget(interface);
			close(control);
			return DHCP_EXIT_LOST;
		}
		what = "reboot";
		if (request->mode == DHCPC_RENEW)
			what = "renew";
		else if (request->mode == DHCPC_REBIND)
			what = "rebind";
		report_failure("dhcpc: %s: %s: no answer\n", interface, what);
		close(control);
		return 1;
	}

	/* A refusal: the address is not this client's any more (RFC 2131 section 4.4.5). */
	if (answer.message_type == DHCP_NAK) {
		report_event("dhcpc: %s: lease refused by the server\n", interface);
		if (!request->keep)
			release_lease(control, interface, ifindex, &recorded);
		(void)dhcp_record_forget(interface);
		close(control);
		return DHCP_EXIT_LOST;
	}

	/* An ACK: the server's identifier, netmask and length stand when it left them out. */
	if (answer.server_identifier == 0U)
		answer.server_identifier = recorded.server_identifier;
	if (answer.netmask == 0U) {
		answer.netmask = recorded.netmask;
		answer.broadcast = answer.address | ~answer.netmask;
	}
	if (answer.lease_time == 0U)
		answer.lease_time = recorded.lease_time;

	/* An ACK that configures the interface as before only extends the lease. */
	same = dhcp_lease_same(&recorded, &answer);
	if (same && held) {
		record_lease(interface, &answer);
		report_event("dhcpc: %s: lease extended %u seconds\n", interface, answer.lease_time);
		close(control);
		return 0;
	}

	/* A changed configuration its owner applies is only reported. */
	if (request->keep) {
		report_event("dhcpc: %s: lease changed; left to its owner\n", interface);
		close(control);
		return DHCP_EXIT_CHANGED;
	}

	/* Applies what the ACK changed, and keeps the lease. */
	failed = apply_lease(control, interface, ifindex, &recorded, &answer, held);
	if (failed != 0) {
		report_failure("dhcpc: %s: configuration: %s\n", interface, strerror(errno));
		close(control);
		return 1;
	}
	record_lease(interface, &answer);
	report_event("dhcpc: %s: lease confirmed and applied, %u seconds\n", interface,
	    answer.lease_time);
	close(control);

	/* Succeeded: the interface is configured as the ACK says. */
	return DHCP_EXIT_CHANGED;
}

/*
 * Sends the refresh's DHCPREQUEST and waits for the answer, sending again
 * after 2, 4 and then 8 seconds until DEADLINE.  Returns 1 with the ACK or
 * NAK in ANSWER, 0 when none came, or -1 when it could not be asked.
 */
static int
refresh_exchange(
	const struct refresh_request *request,
	const struct dhcp_lease *recorded,
	const uint8_t mac[6],
	uint64_t deadline,
	struct dhcp_lease *answer)
{
	enum dhcp_request_state state;
	struct sockaddr_in client;
	struct sockaddr_in server;
	uint8_t packet[600];
	size_t packet_length;
	uint64_t wait;
	uint64_t until;
	uint64_t now;
	uint32_t address;
	uint32_t xid;
	ssize_t sent;
	int descriptor;
	int enabled;
	int failed;
	int answered;

	/* The request's state, the address it names, and where it goes. */
	memset(&server, 0, sizeof(server));
	server.sin_family = AF_INET;
	server.sin_port = htons(67);
	server.sin_addr.s_addr = INADDR_BROADCAST;
	address = recorded->address;
	if (request->mode == DHCPC_RENEW) {
		state = DHCP_REQUEST_RENEWING;
		server.sin_addr.s_addr = recorded->server_identifier;
	} else if (request->mode == DHCPC_REBIND) {
		state = DHCP_REQUEST_REBINDING;
	} else {
		state = DHCP_REQUEST_INIT_REBOOT;
	}

	/* A socket on the client port of this interface, allowed to broadcast. */
	descriptor = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (descriptor < 0)
		return -1;
	enabled = 1;
	failed = setsockopt(descriptor, SOL_SOCKET, SO_BINDTODEVICE, request->interface,
			    (socklen_t)strlen(request->interface) + 1U);
	if (failed == 0) {
		failed = setsockopt(descriptor, SOL_SOCKET, SO_BROADCAST, &enabled,
				    sizeof(enabled));
	}
	memset(&client, 0, sizeof(client));
	client.sin_family = AF_INET;
	client.sin_port = htons(68);
	client.sin_addr.s_addr = INADDR_ANY;
	if (failed == 0)
		failed = bind(descriptor, (struct sockaddr *)&client, sizeof(client));
	if (failed != 0) {
		report_failure("dhcpc: %s: socket: %s\n", request->interface, strerror(errno));
		close(descriptor);
		return -1;
	}

	/* Sends the request and waits, longer each time, until the deadline. */
	xid = transaction_id(mac);
	wait = REFRESH_FIRST_WAIT_US;
	answered = 0;
	now = netutil_monotonic_us();
	while (!timed_out && now < deadline) {
		failed = dhcp_build_request(packet, sizeof(packet), &packet_length, state, xid,
					    mac, address, 0);
		if (failed != 0)
			break;
		sent = sendto(descriptor, packet, packet_length, 0,
			      (struct sockaddr *)&server, sizeof(server));
		if (sent < 0 && request->verbose)
			report_event("dhcpc: %s: send: %s\n", request->interface, strerror(errno));

		/* Waits for this send's answer, at most until the deadline. */
		until = netutil_monotonic_us() + wait;
		if (until > deadline)
			until = deadline;
		answered = receive_answer(descriptor, xid, mac, until, answer);
		if (answered != 0)
			break;

		/* The next wait is twice as long, up to the longest. */
		wait *= 2U;
		if (wait > REFRESH_LONGEST_WAIT_US)
			wait = REFRESH_LONGEST_WAIT_US;
		now = netutil_monotonic_us();
	}
	close(descriptor);

	/* Reports a send that could not be built or received as a failure. */
	if (answered < 0)
		return -1;

	/* Reports whether an ACK or a NAK came. */
	return answered;
}

/*
 * Waits until UNTIL for the server's ACK or NAK to transaction XID.
 * Returns 1 with it in ANSWER, 0 when the time ran out, or -1 on failure.
 */
static int
receive_answer(
	int descriptor,
	uint32_t xid,
	const uint8_t mac[6],
	uint64_t until,
	struct dhcp_lease *answer)
{
	struct sockaddr_in source;
	socklen_t source_length;
	uint8_t packet[600];
	ssize_t count;
	int failed;

	/* Reads each message until the answer, or the end of the wait. */
	for (;;) {
		failed = set_receive_deadline(descriptor, until);
		if (failed != 0)
			return 0;
		source_length = sizeof(source);
		count = recvfrom(descriptor, packet, sizeof(packet), 0,
				 (struct sockaddr *)&source, &source_length);

		/* A wait that ran out, or a signal, is looked at again by the deadline. */
		if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
			continue;
		if (count < 0)
			return -1;

		/* Passes over a message that is not a server's to this transaction. */
		if (source.sin_port != htons(67))
			continue;
		failed = dhcp_parse(packet, (size_t)count, xid, mac, answer);
		if (failed != 0)
			continue;

		/* An ACK or a NAK answers; an OFFER here belongs to nothing. */
		if (answer->message_type == DHCP_ACK || answer->message_type == DHCP_NAK)
			return 1;
	}
}

/*
 * Tells whether a recorded lease is still valid by the clock, for an
 * INIT-REBOOT.  The caller's word (-l) vouches for it.  Otherwise the
 * wall clock measures it from when it was obtained, but only a clock that
 * has been set (not before DHCP_CLOCK_FLOOR) and has not gone back past
 * that moment.  Returns 1 when valid, -1 when it has ended, and 0 when
 * the clock cannot tell.
 */
static int
lease_clock_state(
	const struct refresh_request *request,
	const struct dhcp_lease *recorded,
	uint64_t obtained)
{
	time_t now;
	uint64_t seconds;

	/* The caller measured it on its own clock. */
	if (request->left != 0U)
		return 1;

	/* A lease that never runs out is valid however the clock reads. */
	if (recorded->lease_time == DHCP_INFINITE)
		return 1;

	/* A clock not set, or set back before the lease, cannot measure it. */
	now = time(NULL);
	if (now < 0)
		return 0;
	seconds = (uint64_t)now;
	if (seconds < DHCP_CLOCK_FLOOR || obtained == 0U || seconds < obtained)
		return 0;

	/* A lease whose whole length has passed has ended. */
	if (seconds - obtained >= recorded->lease_time)
		return -1;

	/* Succeeded: the lease is valid by the clock. */
	return 1;
}

/*
 * Applies an ACK's configuration where it differs from the lease before,
 * or all of it when the interface no longer held the address (HELD 0).  A
 * default route the lease's router did not change is left as it is, so
 * that one networkd withdrew for another interface stays withdrawn.
 * Returns 0, or -1 with errno set.
 */
static int
apply_lease(
	int descriptor,
	const char *interface,
	uint32_t ifindex,
	const struct dhcp_lease *before,
	const struct dhcp_lease *after,
	int held)
{
	struct rtentry route;
	struct in_addr value;
	int route_changed;
	int dns_changed;
	int failed;
	unsigned index;

	/* The address and its subnet, netmask first as when a lease is had. */
	if (!held || before->address != after->address ||
	    before->netmask != after->netmask ||
	    before->broadcast != after->broadcast) {
		value.s_addr = after->netmask;
		failed = set_address(descriptor, interface, SIOCSIFNETMASK, value);
		if (failed != 0)
			return -1;
		value.s_addr = after->broadcast;
		failed = set_address(descriptor, interface, SIOCSIFBRDADDR, value);
		if (failed != 0)
			return -1;
		value.s_addr = after->address;
		failed = set_address(descriptor, interface, SIOCSIFADDR, value);
		if (failed != 0)
			return -1;
	}

	/* Whether the default route is to be put again: a new router or a new address. */
	route_changed = 0;
	if (!held || before->address != after->address)
		route_changed = 1;
	if ((before->router_count == 0U) != (after->router_count == 0U))
		route_changed = 1;
	if (before->router_count != 0U && after->router_count != 0U &&
	    before->routers[0] != after->routers[0])
		route_changed = 1;

	/* Replaces the interface's default route with the lease's router's. */
	if (route_changed) {
		failed = delete_interface_default(descriptor, ifindex);
		if (failed != 0)
			return -1;
	}
	if (route_changed && after->router_count != 0U) {
		memset(&route, 0, sizeof(route));
		route.rt_flags = RTF_UP | RTF_GATEWAY | RTF_DYNAMIC;
		route.rt_ifindex = ifindex;
		sockaddr_value(&route.rt_dst, 0);
		sockaddr_value(&route.rt_genmask, 0);
		sockaddr_value(&route.rt_gateway, after->routers[0]);
		failed = ioctl(descriptor, SIOCADDRT, &route);
		if (failed != 0)
			return -1;
	}

	/* Whether the name servers or search list changed. */
	dns_changed = !held;
	if (before->dns_count != after->dns_count)
		dns_changed = 1;
	for (index = 0; !dns_changed && index < after->dns_count; index++) {
		if (before->dns_servers[index] != after->dns_servers[index])
			dns_changed = 1;
	}
	if (!dns_changed && strcmp(before->search, after->search) != 0)
		dns_changed = 1;

	/* Merges the new resolver settings, or takes out this interface's previous ones. */
	if (dns_changed) {
		failed = write_resolver(interface, after);
		if (failed != 0) {
			/* The lease is applied; only the resolver file is not. */
			report_failure(
			    "dhcpc: %s: warning: /etc/resolv.conf could not be written: %s; the lease is kept\n",
			    interface, strerror(errno));
		}
	}

	/* Succeeded: the interface is configured as AFTER says. */
	return 0;
}

/*
 * Takes off what a lease configured: the address when the interface
 * still holds it (netmask first, which removes the subnet's route), the
 * interface's default routes, and the resolver file when this interface's
 * lease wrote it.  Each is tried whatever became of the one before.
 */
static void
release_lease(
	int descriptor,
	const char *interface,
	uint32_t ifindex,
	const struct dhcp_lease *recorded)
{
	struct in_addr current;
	struct in_addr zero;
	int failed;

	/* The address, only when it is still the lease's. */
	zero.s_addr = 0;
	failed = get_address(descriptor, interface, SIOCGIFADDR, &current);
	if (failed == 0 && current.s_addr == recorded->address) {
		(void)set_address(descriptor, interface, SIOCSIFNETMASK, zero);
		(void)set_address(descriptor, interface, SIOCSIFBRDADDR, zero);
		(void)set_address(descriptor, interface, SIOCSIFADDR, zero);
	}

	/* The default routes through the interface, which nothing can use now. */
	(void)delete_interface_default(descriptor, ifindex);

	/* Takes this interface's resolver entries out of /etc/resolv.conf. */
	(void)write_resolver(interface, NULL);
}

/*
 * Records a lease with the wall-clock second it was had, for its refreshes
 * (networkd times them) and for an INIT-REBOOT after a restart.  A record
 * that cannot be written is only said; the lease is still had.
 */
static void
record_lease(
	const char *interface,
	const struct dhcp_lease *lease)
{
	time_t now;
	int failed;

	/* The second it was had, 0 for a clock that cannot say. */
	now = time(NULL);
	if (now < 0)
		now = 0;

	/* The record, replacing the one before. */
	failed = dhcp_record_write(interface, lease, (uint64_t)now);
	if (failed != 0)
		report_event("dhcpc: %s: lease not recorded: %s\n", interface, strerror(errno));
}

/* Tells the progress of a DHCP transaction on the standard output. */
static void
report_event(
	const char *format,
	...)
{
	va_list arguments;

	/* Writes the progress to the standard output. */
	va_start(arguments, format);
	report_message(STDOUT_FILENO, format, arguments);
	va_end(arguments);
}

/*
 * Publishes why a DHCP transaction failed.
 *
 * The standard error carries it to whoever ran dhcpc: networkd keeps what
 * its child printed there as the diagnostic it answers and logs with.  Only
 * failures go there, so that the stage is not crowded out of networkd's
 * bounded diagnostic by the progress lines before it.
 */
static void
report_failure(
	const char *format,
	...)
{
	va_list arguments;

	/* Writes the failure to the standard error. */
	va_start(arguments, format);
	report_message(STDERR_FILENO, format, arguments);
	va_end(arguments);
}

/* Formats one diagnostic line and writes it where it is to be read. */
static void
report_message(
	int descriptor,
	const char *format,
	va_list arguments)
{
	char message[256];
	int length;
	int saved;

	/* Diagnostics cannot change a DHCP transaction's outcome or errno. */
	saved = errno;
	length = vsnprintf(message, sizeof(message), format, arguments);

	/* A line that did not fit is dropped rather than written cut short. */
	if (length < 0 || (size_t)length >= sizeof(message)) {
		errno = saved;
		return;
	}

	/* One write, so that the line stays whole; what cannot be written is lost. */
	(void)write(descriptor, message, (size_t)length);
	errno = saved;
}

/* Supports the usage operation. */
static int
usage(
	void)
{
	puts("usage: dhcpc [-n] [-v] [-t seconds] [interface]\n"
	     "       dhcpc -R | -B | -V [-l seconds] [-k] [-n] [-v] [-t seconds] [interface]\n"
	     "       dhcpc -X [-n] [-v] [interface]\n"
	     "       dhcpc -6 [-i | -r | -D] [-n] [-v] [-t seconds] [interface]");

	/* Reports operation failure. */
	return 2;
}

/* Supports the select interface operation. */
static int
select_interface(
	int descriptor,
	char name[IFNAMSIZ])
{
	struct ifreq *items, request;
	unsigned count, index, candidates;

	candidates = 0;

	/* Handles a failed netutil interfaces operation. */
	if (netutil_interfaces(descriptor, &items, &count) != 0)
		return -1;

	/* Process each remaining element. */
	for (index = 0; index < count; index++) {
		/* Handles a failed if request operation. */
		if (if_request(descriptor, items[index].ifr_name, SIOCGIFFLAGS,
			       &request) == 0 &&
		    (request.ifr_flags & IFF_BROADCAST) != 0) {
			strncpy(name, items[index].ifr_name, IFNAMSIZ - 1U);
			candidates++;
		}
	}
	free(items);

	/* Handles the candidates condition. */
	if (candidates != 1U) {
		errno = candidates == 0 ? ENODEV : EBUSY;

		/* Reports operation failure. */
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the if request operation. */
static int
if_request(
	int descriptor,
	const char *name,
	unsigned long command,
	struct ifreq *request)
{
	int function_result;

	/* Handles a failed netutil ifreq operation. */
	if (netutil_ifreq(request, name) != 0)
		return -1;

	/* Obtains the ioctl result. */
	function_result = ioctl(descriptor, command, request);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the prepare interface operation. */
static int
prepare_interface(
	int descriptor,
	const char *name,
	uint64_t deadline,
	struct snapshot *saved,
	int *rollback_error)
{
	struct ifreq request;
	struct in_addr zero = {0};
	int saved_errno;

	/* Handles a failed snapshot interface operation. */
	if (snapshot_interface(descriptor, name, saved) != 0)
		return -1;

	/* Handles a failed netutil ifreq operation. */
	if (netutil_ifreq(&request, name) != 0)
		return -1;
	request.ifr_flags = saved->flags | IFF_UP;

	/* Handles a failed ioctl operation. */
	if (ioctl(descriptor, SIOCSIFFLAGS, &request) != 0)
		return -1;

	/* Handles a failed wait for carrier operation. */
	if (wait_for_carrier(descriptor, name, deadline) == 0 &&
	    set_address(descriptor, name, SIOCSIFADDR, zero) == 0 &&
	    set_address(descriptor, name, SIOCSIFNETMASK, zero) == 0 &&
	    set_address(descriptor, name, SIOCSIFBRDADDR, zero) == 0)

		/* Reports successful completion. */
		return 0;

	saved_errno = errno;

	/* Handles an operation failure. */
	if (restore_interface(descriptor, name, saved) != 0 &&
	    rollback_error != NULL)
		*rollback_error = errno;
	errno = saved_errno;

	/* Reports operation failure. */
	return -1;
}

/* Supports the snapshot interface operation. */
static int
snapshot_interface(
	int descriptor,
	const char *name,
	struct snapshot *saved)
{
	struct ifreq request;

	memset(saved, 0, sizeof(*saved));

	/* Handles a failed if request operation. */
	if (if_request(descriptor, name, SIOCGIFFLAGS, &request) != 0)
		return -1;
	saved->flags = request.ifr_flags;

	/* Handles a failed get address operation. */
	if (get_address(descriptor, name, SIOCGIFADDR, &saved->address) != 0 ||
	    get_address(descriptor, name, SIOCGIFNETMASK, &saved->mask) != 0 ||
	    get_address(descriptor, name, SIOCGIFBRDADDR, &saved->broadcast) != 0)

		/* Reports operation failure. */
		return -1;

	/* Reports successful completion. */
	return 0;
}

/* Supports the get address operation. */
static int
get_address(
	int descriptor,
	const char *name,
	unsigned long command,
	struct in_addr *address)
{
	struct ifreq request;

	/* Handles a failed if request operation. */
	if (if_request(descriptor, name, command, &request) != 0)
		return -1;
	*address = ((struct sockaddr_in *)&request.ifr_addr)->sin_addr;
	/* Reports successful completion. */
	return 0;
}

/* Supports the wait for carrier operation. */
static int
wait_for_carrier(
	int descriptor,
	const char *name,
	uint64_t deadline)
{
	struct ifreq request;
	uint64_t now, remaining;
	useconds_t delay;

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		now = netutil_monotonic_us();

		/* Handles the timed out condition. */
		if (timed_out || now >= deadline) {
			errno = ETIMEDOUT;

			/* Reports operation failure. */
			return -1;
		}

		/* Handles a failed if request operation. */
		if (if_request(descriptor, name, SIOCGIFFLAGS, &request) != 0)
			return -1;

		/* Handles the request condition. */
		if ((request.ifr_flags & IFF_RUNNING) != 0)
			return 0;
		now = netutil_monotonic_us();

		/* Handles the now condition. */
		if (now >= deadline) {
			errno = ETIMEDOUT;

			/* Reports operation failure. */
			return -1;
		}
		remaining = deadline - now;
		delay = (useconds_t)(remaining < CARRIER_POLL_INTERVAL_US ?
		    remaining : CARRIER_POLL_INTERVAL_US);

		/* Handles the reported system error. */
		if (usleep(delay) != 0 && errno != EINTR)
			return -1;
	}
}

/* Supports the set address operation. */
static int
set_address(
	int descriptor,
	const char *name,
	unsigned long command,
	struct in_addr address)
{
	int function_result;
	struct ifreq request;
	struct sockaddr_in *inet;

	/* Handles a failed netutil ifreq operation. */
	if (netutil_ifreq(&request, name) != 0)
		return -1;
	inet = (struct sockaddr_in *)&request.ifr_addr;
	inet->sin_family = AF_INET;
	inet->sin_addr = address;

	/* Obtains the ioctl result. */
	function_result = ioctl(descriptor, command, &request);

	/* Returns the computed result. */
	return function_result;
}

/* Supports the restore interface operation. */
static int
restore_interface(
	int descriptor,
	const char *name,
	const struct snapshot *saved)
{
	struct ifreq request;
	int first_error;

	first_error = 0;

	/* Attempt every field even if an earlier restoration fails. */
	if (set_address(descriptor, name, SIOCSIFNETMASK, saved->mask) != 0)
		first_error = errno;

	/* Handles an operation failure. */
	if (set_address(descriptor, name, SIOCSIFBRDADDR, saved->broadcast) != 0 &&
	    first_error == 0)
		first_error = errno;

	/* Handles an operation failure. */
	if (set_address(descriptor, name, SIOCSIFADDR, saved->address) != 0 &&
	    first_error == 0)
		first_error = errno;

	/* Handles a failed netutil ifreq operation. */
	if (netutil_ifreq(&request, name) == 0) {
		request.ifr_flags = saved->flags;

		/* Handles an operation failure. */
		if (ioctl(descriptor, SIOCSIFFLAGS, &request) != 0 &&
		    first_error == 0)
			first_error = errno;
	} else if (first_error == 0)
		first_error = errno;

	/* Handles an operation failure. */
	if (first_error != 0) {
		errno = first_error;

		/* Reports operation failure. */
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the find interface default operation. */
static int
find_interface_default(
	int descriptor,
	uint32_t ifindex,
	struct rtentry *saved)
{
	struct rtentry entry;
	unsigned ordinal;

	/* Process each element required by the operation. */
	for (ordinal = 0;; ordinal++) {
		memset(&entry, 0, sizeof(entry));
		entry.rt_index = ordinal;

		/* Handles a failed ioctl operation. */
		if (ioctl(descriptor, SIOCGRTENTRY, &entry) != 0)
			return errno == ENOENT ? 0 : -1;

		/* Handles the entry condition. */
		if (entry.rt_ifindex == ifindex &&
		    ((struct sockaddr_in *)&entry.rt_dst)->sin_addr.s_addr ==
			0 &&
		    ((struct sockaddr_in *)&entry.rt_genmask)
			    ->sin_addr.s_addr == 0) {
			*saved = entry;
			/* Reports operation failure. */
			return 1;
		}
	}
}

/* Supports the delete interface default operation. */
static int
delete_interface_default(
	int descriptor,
	uint32_t ifindex)
{
	struct rtentry entry;
	unsigned ordinal;

	/* Continue until the operation reaches a terminal state. */
	ordinal = 0;
	for (;;) {
		memset(&entry, 0, sizeof(entry));
		entry.rt_index = ordinal;

		/* Handles a failed ioctl operation. */
		if (ioctl(descriptor, SIOCGRTENTRY, &entry) != 0)
			return errno == ENOENT ? 0 : -1;

		/* Handles the entry condition. */
		if (entry.rt_ifindex == ifindex &&
		    ((struct sockaddr_in *)&entry.rt_dst)->sin_addr.s_addr ==
			0 &&
		    ((struct sockaddr_in *)&entry.rt_genmask)
			    ->sin_addr.s_addr == 0) {
			/* Handles a failed ioctl operation. */
			if (ioctl(descriptor, SIOCDELRT, &entry) != 0)
				return -1;
			continue;
		}
		ordinal++;
	}
}

/* Supports the transaction id operation. */
static uint32_t
transaction_id(
	const uint8_t mac[6])
{
	uint32_t value;
	unsigned i;

	/* Process each element required by the operation. */
	value = (uint32_t)netutil_monotonic_us();
	for (i = 0; i < 6U; i++)
		value = value * 33U ^ mac[i];

	/* Returns the computed result. */
	return value;
}

/* Supports the deadline check operation. */
static int
deadline_check(
	uint64_t deadline)
{
	/* Handles a failed netutil monotonic us operation. */
	if (timed_out || netutil_monotonic_us() >= deadline) {
		errno = ETIMEDOUT;

		/* Reports operation failure. */
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/* Supports the set receive deadline operation. */
static int
set_receive_deadline(
	int descriptor,
	uint64_t deadline)
{
	int function_result;
	struct timeval timeout;
	uint64_t now, remaining;

	now = netutil_monotonic_us();

	/* Handles the timed out condition. */
	if (timed_out || now >= deadline) {
		errno = ETIMEDOUT;

		/* Reports operation failure. */
		return -1;
	}
	remaining = deadline - now;

	/* Handles the remaining condition. */
	if (remaining > 1000000U)
		remaining = 1000000U;
	timeout.tv_sec = (time_t)(remaining / 1000000U);
	timeout.tv_usec = (long)(remaining % 1000000U);

	/*
 * The deadline check above excludes zero.  Preserve a nonzero socket
	 * timeout even on a sub-microsecond clock-resolution boundary. */
	if (timeout.tv_sec == 0 && timeout.tv_usec == 0)
		timeout.tv_usec = 1;

	/* Obtains the setsockopt result. */
	function_result = setsockopt(descriptor, SOL_SOCKET, SO_RCVTIMEO, &timeout,
	    sizeof(timeout));

	/* Returns the computed result. */
	return function_result;
}

/* Supports the sockaddr value operation. */
static void
sockaddr_value(
	struct sockaddr *address,
	uint32_t value)
{
	struct sockaddr_in *inet;

	inet = (struct sockaddr_in *)address;
	memset(address, 0, sizeof(*address));
	inet->sin_family = AF_INET;
	inet->sin_addr.s_addr = value;
}

/* Reads /etc/resolv.conf up to CAPACITY bytes; ENOENT gives length 0, full buffer gives EFBIG. */
static int
resolver_read(
	char *buffer,
	size_t capacity,
	size_t *length)
{
	ssize_t count;
	size_t used;
	int descriptor;
	int saved_errno;

	/* Opens the existing resolver file, or treats a missing file as empty. */
	descriptor = open(RESOLVER_PATH, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0) {
		if (errno == ENOENT) {
			*length = 0U;
			return 0;
		}
		return -1;
	}

	/* Reads until EOF or the capacity limit. */
	used = 0U;
	for (;;) {
		if (used >= capacity) {
			(void)close(descriptor);
			errno = EFBIG;
			return -1;
		}

		count = read(descriptor, buffer + used, capacity - used);
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0) {
			saved_errno = errno;
			(void)close(descriptor);
			errno = saved_errno;
			return -1;
		}
		if (count == 0)
			break;
		used += (size_t)count;
	}

	/* Closes the file and returns the number of bytes read. */
	if (close(descriptor) != 0)
		return -1;
	*length = used;

	/* Succeeded. */
	return 0;
}

/* Atomically replaces /etc/resolv.conf with TEXT of LENGTH bytes via a temporary file. */
static int
resolver_replace(
	const char *text,
	size_t length)
{
	char temporary[128];
	ssize_t count;
	size_t offset;
	int descriptor;
	int saved_errno;

	/* Names a sibling temporary file for this process. */
	if (snprintf(temporary, sizeof(temporary), "/etc/resolv.conf.tmp.%ld",
		     (long)getpid()) >= (int)sizeof(temporary)) {
		errno = EOVERFLOW;
		return -1;
	}

	/*
	 * A file of this name is left over from an earlier boot whose dhcpc had
	 * the same process ID (BUG-326); no running process owns it.
	 */
	if (unlink(temporary) != 0 && errno != ENOENT)
		return -1;
	descriptor = open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (descriptor < 0)
		return -1;

	/* Writes all bytes to the temporary file. */
	offset = 0U;
	while (offset < length) {
		count = write(descriptor, text + offset, length - offset);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			saved_errno = count < 0 ? errno : EIO;
			(void)close(descriptor);
			(void)unlink(temporary);
			errno = saved_errno;
			return -1;
		}
		offset += (size_t)count;
	}

	/* Flushes data to disk before closing and renaming. */
	if (fsync(descriptor) != 0) {
		saved_errno = errno;
		(void)close(descriptor);
		(void)unlink(temporary);
		errno = saved_errno;
		return -1;
	}
	if (close(descriptor) != 0) {
		saved_errno = errno;
		(void)unlink(temporary);
		errno = saved_errno;
		return -1;
	}
	if (rename(temporary, RESOLVER_PATH) != 0) {
		saved_errno = errno;
		(void)unlink(temporary);
		errno = saved_errno;
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Merges INTERFACE's DHCPv4 resolver entries (or removes them when AFTER is NULL or empty). */
static int
write_resolver(
	const char *interface,
	const struct dhcp_lease *after)
{
	struct resolvconf_part before_part;
	struct resolvconf_part after_part;
	struct resolvconf_change change;
	struct resolvconf_result result;
	struct dhcp_lease recorded;
	uint64_t obtained;
	char owner[IFNAMSIZ];
	char head[sizeof(RESOLVCONF_DHCP_HEAD) + IFNAMSIZ];
	size_t input_length;
	int has_owner;
	int removing;
	int head_length;
	int status;
	int failed;

	/* The file is its owner's to write (-n). */
	if (resolver_untouched)
		return 0;

	/* Reads the current resolver file without modifying an oversized file. */
	failed = resolver_read(resolver_input, sizeof(resolver_input), &input_length);
	if (failed != 0)
		return -1;

	/* Finds which interface currently owns the DHCPv4 entries in the file. */
	has_owner = resolvconf_dhcp_owner(resolver_input, input_length, owner, sizeof(owner));

	/* Builds the replacement part when AFTER supplies servers or search domains. */
	removing = 1;
	memset(&after_part, 0, sizeof(after_part));
	if (after != NULL) {
		resolvconf_part_ipv4(&after_part, after->dns_servers, after->dns_count, after->search);
		if (!resolvconf_part_empty(&after_part))
			removing = 0;
	}

	/* Prepares the merge parameters for removing or installing this interface's part. */
	memset(&change, 0, sizeof(change));
	change.place = RESOLVCONF_FIRST;
	if (removing) {
		/* Leaves the file untouched unless this interface currently owns the DHCPv4 entries. */
		if (!has_owner || strcmp(owner, interface) != 0)
			return 0;

		if (dhcp_record_read(interface, &recorded, &obtained) == 0) {
			resolvconf_part_ipv4(&before_part,
					     recorded.dns_servers,
					     recorded.dns_count,
					     recorded.search);
			change.before = &before_part;
			change.before_count = 1U;
		}
		change.head = "# Generated by dhcpc";
	} else {
		/* Replaces the current owner's recorded DHCPv4 entries with this lease's entries. */
		if (has_owner && dhcp_record_read(owner, &recorded, &obtained) == 0) {
			resolvconf_part_ipv4(&before_part,
					     recorded.dns_servers,
					     recorded.dns_count,
					     recorded.search);
			change.before = &before_part;
			change.before_count = 1U;
		}
		head_length = snprintf(head, sizeof(head), "%s%s", RESOLVCONF_DHCP_HEAD, interface);
		if (head_length < 0 || (size_t)head_length >= sizeof(head)) {
			errno = ENAMETOOLONG;
			return -1;
		}
		change.after = &after_part;
		change.head = head;
	}

	/* Computes the merged resolver text. */
	status = resolvconf_merge(resolver_input,
				  input_length,
				  &change,
				  resolver_output,
				  sizeof(resolver_output),
				  &result);
	if (status < 0) {
		errno = EOVERFLOW;
		return -1;
	}
	if (status == 0)
		return 0;

	/* Unlinks an empty file when removing, or atomically writes the updated text. */
	if (removing && result.empty) {
		if (unlink(RESOLVER_PATH) != 0 && errno != ENOENT)
			return -1;
		return 0;
	}

	failed = resolver_replace(resolver_output, strlen(resolver_output));
	if (failed != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Installs SIGALRM and SIGTERM without SA_RESTART so blocking waits return EINTR. */
static void
install_timeout_signals(
	void)
{
	struct sigaction action;

	/* Leaves sa_flags zero so recvfrom and other waits fail with EINTR. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = timeout_handler;
	sigemptyset(&action.sa_mask);
	action.sa_flags = 0;
	(void)sigaction(SIGALRM, &action, NULL);
	(void)sigaction(SIGTERM, &action, NULL);
}

/* Supports the timeout handler operation. */
static void
timeout_handler(
	int signal_number)
{
	(void)signal_number;
	timed_out = 1;
}
