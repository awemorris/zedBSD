/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The receiving side of Network Display (Display Mode).
 *
 * A sink is one waiting period of a device that offers itself as an extra
 * display.  It makes an X25519 key and a nonce, builds the advertisement
 * (the device's name, size and the public key), sends it to the broadcast
 * addresses (and to destinations the caller adds), and decrypts the offer a
 * PC sends back to the socket's port.  The offer carries the port, the user
 * and the password of the PC's RDP server; the sink hands them over as an
 * rdp_host_entry for the RDP client to connect to.
 *
 * The sink keeps no time and shows nothing: the caller advertises every
 * NETDISP_SINK_ADV_MS and looks for an offer as often as it likes.  It knows
 * nothing of a terminal session or a window, so mikuterm's tab and the
 * stand-alone Android app share it, and a host test can drive it.  The wire
 * format and the cryptography are netdisp-proto's.
 */

#include "netdisp-sink.h"

#include <compat/crypto/crypto.h>
#include <compat/crypto/rand.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
typedef SOCKET nd_sock_t;
#define ND_INVALID_SOCK INVALID_SOCKET
#define nd_close_sock(s) closesocket(s)
#else
typedef int nd_sock_t;
#define ND_INVALID_SOCK (-1)
#define nd_close_sock(s) close(s)
#endif

/* The name advertised when the caller gives none. */
#define SINK_DEFAULT_NAME	"DisplaySink"

/* The size advertised when the caller gives none, and the limits of what it may ask for. */
#define SINK_DEFAULT_WIDTH	1280U
#define SINK_DEFAULT_HEIGHT	720U
#define SINK_SIZE_MIN		200U
#define SINK_SIZE_MAX		8192U

/* The scale advertised when the caller gives none, in 1/120 units (100%). */
#define SINK_DEFAULT_SCALE120	120U

/* How many network interfaces are looked at for broadcast addresses. */
#define SINK_INTERFACES_MAX	64U

/* The biggest datagram read; an offer is smaller. */
#define SINK_RECEIVE_SIZE	512U

/*
 * One waiting period.
 *
 * The caller owns it from netdisp_sink_open to netdisp_sink_close and uses
 * it from one thread at a time.  sk is the secret half of the key the
 * advertisement's public key belongs to; it is wiped when the sink goes.
 * adv and packet are the same advertisement, as a structure and as it goes
 * on the wire (length bytes); they change together in netdisp_sink_update.
 */
struct netdisp_sink {
	nd_sock_t sock;
	uint8_t sk[NETDISP_KEY_LEN];
	struct netdisp_adv adv;
	uint8_t packet[NETDISP_ADV_MAX_LEN];
	size_t length;
	char fingerprint[10];
	uint32_t target_address[NETDISP_SINK_TARGETS];
	uint16_t target_port[NETDISP_SINK_TARGETS];
	unsigned targets;
};

/*
 * One IPv4 address of this machine's up, non-loopback interfaces, with its
 * netmask, both in network order.
 */
struct sink_interface {
	uint32_t address;
	uint32_t netmask;
};

static int sink_set_nonblock(nd_sock_t sock);
static int sink_would_block(void);
static unsigned sink_size(unsigned wanted, unsigned fallback);
static int sink_build_adv(const struct netdisp_sink_options *options, struct netdisp_adv *adv, uint8_t *packet, size_t *length);
static unsigned sink_interfaces(nd_sock_t sock, struct sink_interface *list, unsigned capacity);
static int sink_directed_broadcast(const struct sink_interface *interface, uint32_t *broadcast);
static void sink_send_to(nd_sock_t sock, const uint8_t *packet, size_t length, uint32_t address, uint16_t port);
static void sink_append_address(char *out, size_t size, size_t *offset, uint32_t address, const char *separator);

/*
 * Opens a sink: makes the key and the advertisement and the UDP socket.
 *
 * Returns 0 and the sink in *out, or an errno value with *out NULL and a
 * fixed text saying what failed in *why.
 */
int
netdisp_sink_open(
	const struct netdisp_sink_options *options,
	struct netdisp_sink **out,
	const char **why)
{
	struct netdisp_sink *sink;
	struct sockaddr_in address;
	socklen_t address_length;
	uint8_t pk[NETDISP_KEY_LEN];
	uint8_t nonce[NETDISP_NONCE_LEN];
	const char *reason;
	int broadcast;
	int status;
	int error;
#ifdef _WIN32
	WSADATA wsa;
	BOOL connreset;
	DWORD returned;
#endif

	/* Starts with a clean answer for the failure paths. */
	if (why != NULL)
		*why = NULL;

	/* Refuses a call that has nowhere to put the sink. */
	if (options == NULL || out == NULL) {
		if (why != NULL)
			*why = "Invalid arguments.";

		return EINVAL;
	}

	*out = NULL;

	/* Allocates the sink with every field zero and no socket yet. */
	sink = calloc(1U, sizeof(*sink));
	if (sink == NULL) {
		if (why != NULL)
			*why = "Out of memory.";

		return ENOMEM;
	}

	sink->sock = ND_INVALID_SOCK;
	memset(pk, 0, sizeof(pk));
	memset(nonce, 0, sizeof(nonce));
	error = EIO;
	reason = NULL;

#ifdef _WIN32
	/* Starts Winsock for this thread of work. */
	status = WSAStartup(MAKEWORD(2, 2), &wsa);
	if (status != 0) {
		reason = "WSAStartup failed.";
		goto failed;
	}
#endif

	/* Makes the key and the nonce this waiting period is known by. */
	status = netdisp_generate_keypair(sink->sk, pk, nonce);
	if (status != 0) {
		reason = "Failed to generate X25519 keypair.";
		goto failed;
	}

	/* Takes the caller's device id, or makes a random one. */
	if (options->device_id != NULL) {
		memcpy(sink->adv.device_id, options->device_id, NETDISP_DEVICE_ID_LEN);
	} else {
		status = RAND_bytes(sink->adv.device_id, NETDISP_DEVICE_ID_LEN);
		if (status != 1) {
			reason = "Failed to generate X25519 keypair.";
			goto failed;
		}
	}

	/* Keeps the public half of the key in the advertisement, and the code the user compares. */
	memcpy(sink->adv.nonce, nonce, NETDISP_NONCE_LEN);
	memcpy(sink->adv.pk, pk, NETDISP_KEY_LEN);
	netdisp_fingerprint_hex(pk, nonce, sink->fingerprint);

	/* Opens the UDP socket the offer comes back to. */
	sink->sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (sink->sock == ND_INVALID_SOCK) {
		reason = "Failed to create UDP socket.";
		goto failed;
	}

#ifdef _WIN32
	/* Stops an ICMP port-unreachable of an earlier send from failing the next receive. */
	connreset = FALSE;
	returned = 0;
	(void)WSAIoctl(sink->sock, _WSAIOW(IOC_VENDOR, 12), &connreset, sizeof(connreset), NULL, 0, &returned, NULL, NULL);
#endif

	/* Allows broadcast sends and makes receives return at once. */
	broadcast = 1;
	(void)setsockopt(sink->sock, SOL_SOCKET, SO_BROADCAST, (const char *)&broadcast, sizeof(broadcast));
	(void)sink_set_nonblock(sink->sock);

	/* Binds the socket to a port of the system's choosing, on every interface. */
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_ANY);
	address.sin_port = 0;
	status = bind(sink->sock, (struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		reason = "Failed to bind UDP socket.";
		goto failed;
	}

	/* Learns the port the system chose: the PC sends the offer there. */
	address_length = sizeof(address);
	status = getsockname(sink->sock, (struct sockaddr *)&address, &address_length);
	if (status != 0) {
		reason = "Failed to query UDP reply port.";
		goto failed;
	}

	sink->adv.reply_port = ntohs(address.sin_port);

	/* Builds the advertisement as a structure and as the bytes sent. */
	status = sink_build_adv(options, &sink->adv, sink->packet, &sink->length);
	if (status != 0) {
		reason = "Failed to encode the advertisement.";
		error = EINVAL;
		goto failed;
	}

	/* Wipes the stack copy of the key's public half and hands the sink over. */
	OPENSSL_cleanse(pk, sizeof(pk));
	*out = sink;

	/* Succeeded: the sink waits for an offer. */
	return 0;

failed:
	/* Reports what failed, and frees the sink with its socket and key. */
	OPENSSL_cleanse(pk, sizeof(pk));
	netdisp_sink_close(sink);
	if (why != NULL)
		*why = reason;

	return error;
}

/*
 * Closes the socket, wipes the key and frees the sink.
 */
void
netdisp_sink_close(
	struct netdisp_sink *sink)
{
	/* Ignores a sink that was never made. */
	if (sink == NULL)
		return;

	/* Closes the socket when one was opened. */
	if (sink->sock != ND_INVALID_SOCK)
		nd_close_sock(sink->sock);

	/* Wipes the secret key before the memory goes. */
	OPENSSL_cleanse(sink, sizeof(*sink));
	free(sink);
}

/*
 * Changes the name, the size and the scale in the advertisement.
 */
int
netdisp_sink_update(
	struct netdisp_sink *sink,
	const struct netdisp_sink_options *options)
{
	struct netdisp_adv adv;
	uint8_t packet[NETDISP_ADV_MAX_LEN];
	size_t length;
	int status;

	/* Refuses a call with nothing to change or nothing to change it in. */
	if (sink == NULL || options == NULL)
		return EINVAL;

	/* Builds the new advertisement on a copy, so a failure keeps the old one. */
	adv = sink->adv;
	length = 0U;
	status = sink_build_adv(options, &adv, packet, &length);
	if (status != 0)
		return EINVAL;

	/* Publishes the new advertisement: the key, the nonce and the device id are the old ones. */
	sink->adv = adv;
	memcpy(sink->packet, packet, length);
	sink->length = length;

	/* Succeeded: the next advertisement carries the new name and size. */
	return 0;
}

/*
 * Copies the advertisement.
 */
void
netdisp_sink_adv(
	const struct netdisp_sink *sink,
	struct netdisp_adv *out)
{
	/* Copies the advertisement as made; it holds the public key only. */
	*out = sink->adv;
}

/*
 * Writes the verification code.
 */
void
netdisp_sink_fingerprint(
	const struct netdisp_sink *sink,
	char out[10])
{
	/* Copies the code, with its NUL. */
	memcpy(out, sink->fingerprint, sizeof(sink->fingerprint));
}

/*
 * Writes the broadcast destinations as text.
 */
void
netdisp_sink_broadcasts(
	const struct netdisp_sink *sink,
	char *out,
	size_t size)
{
	struct sink_interface interfaces[SINK_INTERFACES_MAX];
	unsigned count;
	unsigned i;
	size_t offset;
	uint32_t broadcast;
	int found;
	int written;

	/* Ignores a buffer that cannot hold even the limited broadcast address. */
	if (size == 0U)
		return;

	/* Starts with the limited broadcast address, which goes out on every interface. */
	written = snprintf(out, size, "255.255.255.255");
	offset = 0U;
	if (written > 0)
		offset = (size_t)written;

	/* Appends the directed broadcast address of each interface. */
	count = sink_interfaces(sink->sock, interfaces, SINK_INTERFACES_MAX);
	for (i = 0U;
	     i < count;
	     i++) {
		found = sink_directed_broadcast(&interfaces[i], &broadcast);
		if (found)
			sink_append_address(out, size, &offset, broadcast, ", ");
	}
}

/*
 * Writes this machine's IPv4 addresses as text.
 */
void
netdisp_sink_addresses(
	const struct netdisp_sink *sink,
	char *out,
	size_t size)
{
	struct sink_interface interfaces[SINK_INTERFACES_MAX];
	unsigned count;
	unsigned i;
	size_t offset;
	const char *separator;

	/* Ignores a buffer that cannot hold a terminator. */
	if (size == 0U)
		return;

	/* Starts empty: a machine with no address gives an empty text. */
	out[0] = '\0';
	offset = 0U;
	separator = "";

	/* Appends the address of each interface, comma separated. */
	count = sink_interfaces(sink->sock, interfaces, SINK_INTERFACES_MAX);
	for (i = 0U;
	     i < count;
	     i++) {
		sink_append_address(out, size, &offset, interfaces[i].address, separator);
		separator = ", ";
	}
}

/*
 * Adds a destination the advertisement is also sent to.
 */
int
netdisp_sink_add_target(
	struct netdisp_sink *sink,
	uint32_t address,
	uint16_t port)
{
	unsigned i;

	/* Finds the destination when it was added before; adding it again changes nothing. */
	for (i = 0U;
	     i < sink->targets;
	     i++) {
		if (sink->target_address[i] != address)
			continue;
		if (sink->target_port[i] != port)
			continue;

		/* Reports the destination as added: it already is. */
		return 0;
	}

	/* Refuses a destination when the table is full. */
	if (sink->targets >= NETDISP_SINK_TARGETS)
		return ENOSPC;

	/* Records the destination at the end of the table. */
	sink->target_address[sink->targets] = address;
	sink->target_port[sink->targets] = port;
	sink->targets++;

	/* Succeeded: the next advertisement also goes there. */
	return 0;
}

/*
 * Sends the advertisement to the broadcast addresses and the added destinations.
 */
void
netdisp_sink_advertise(
	struct netdisp_sink *sink)
{
	struct sink_interface interfaces[SINK_INTERFACES_MAX];
	unsigned count;
	unsigned i;
	uint32_t broadcast;
	int found;

	/* Sends to the limited broadcast address, which reaches the network of the default route. */
	sink_send_to(sink->sock, sink->packet, sink->length, htonl(INADDR_BROADCAST), (uint16_t)NETDISP_DISCOVERY_PORT);

	/* Sends to the directed broadcast address of each interface, so every network hears it. */
	count = sink_interfaces(sink->sock, interfaces, SINK_INTERFACES_MAX);
	for (i = 0U;
	     i < count;
	     i++) {
		found = sink_directed_broadcast(&interfaces[i], &broadcast);
		if (found)
			sink_send_to(sink->sock, sink->packet, sink->length, broadcast, (uint16_t)NETDISP_DISCOVERY_PORT);
	}

	/* Sends to the destinations the caller added, which a broadcast does not reach. */
	for (i = 0U;
	     i < sink->targets;
	     i++)
		sink_send_to(sink->sock, sink->packet, sink->length, sink->target_address[i], sink->target_port[i]);
}

/*
 * Reads waiting datagrams for an offer that opens with this sink's key.
 */
int
netdisp_sink_receive(
	struct netdisp_sink *sink,
	struct rdp_host_entry *out)
{
	struct netdisp_offer_plain plain;
	struct sockaddr_in from;
	socklen_t from_length;
	uint8_t datagram[SINK_RECEIVE_SIZE];
	char sender[64];
	const char *text;
	ssize_t length;
	unsigned count;
	int status;
	int blocked;

	/* Reads up to the limit of datagrams, so a flood cannot push an offer out of the buffer. */
	for (count = 0U;
	     count < NETDISP_SINK_RECEIVE_MAX;
	     count++) {
		/* Takes the next datagram, if one is waiting. */
		from_length = sizeof(from);
		length = recvfrom(sink->sock, (char *)datagram, sizeof(datagram), 0, (struct sockaddr *)&from, &from_length);

		/* Stops at an empty socket, and reports any other failure. */
		if (length < 0) {
			blocked = sink_would_block();
			if (blocked)
				return EAGAIN;

			return EIO;
		}

		/* Skips a datagram that is empty or does not come from an IPv4 address. */
		if (length == 0 || from.sin_family != AF_INET)
			continue;

		/* Opens the offer; a datagram that is not for this sink's key and device is skipped. */
		status = netdisp_offer_decrypt(datagram, (size_t)length, sink->adv.device_id, sink->sk, sink->adv.pk, sink->adv.nonce, &plain);
		if (status != 0)
			continue;

		/* Names the sender, which is where the PC's RDP server is. */
		memset(sender, 0, sizeof(sender));
		text = inet_ntop(AF_INET, &from.sin_addr, sender, sizeof(sender));
		if (text == NULL) {
			OPENSSL_cleanse(&plain, sizeof(plain));
			continue;
		}

		/* Fills the host entry from the offer and the advertised size. */
		memset(out, 0, sizeof(*out));
		snprintf(out->name, sizeof(out->name), "%s", sender);
		snprintf(out->host_name, sizeof(out->host_name), "%s", sender);
		out->port = plain.rdp_port;
		snprintf(out->user, sizeof(out->user), "%s", plain.username);
		snprintf(out->password, sizeof(out->password), "%s", plain.password);
		out->width = sink->adv.pref_width;
		out->height = sink->adv.pref_height;

		/* Wipes the decrypted offer, whose password is now in the host entry only. */
		OPENSSL_cleanse(&plain, sizeof(plain));

		/* Succeeded: an offer was received and the host entry is filled. */
		return 0;
	}

	/* Reports that no offer was among the datagrams read. */
	return EAGAIN;
}

/* Makes a socket return at once from a receive with nothing waiting. */
static int
sink_set_nonblock(
	nd_sock_t sock)
{
#ifdef _WIN32
	u_long mode;

	/* Turns on the non-blocking mode. */
	mode = 1UL;
	if (ioctlsocket(sock, FIONBIO, &mode) != 0)
		return -1;

	/* Succeeded: receives do not block. */
	return 0;
#else
	int flags;
	int status;

	/* Reads the socket's flags. */
	flags = fcntl(sock, F_GETFL, 0);
	if (flags < 0)
		return -1;

	/* Adds the non-blocking flag. */
	status = fcntl(sock, F_SETFL, flags | O_NONBLOCK);
	if (status != 0)
		return -1;

	/* Succeeded: receives do not block. */
	return 0;
#endif
}

/* Tells whether the last socket failure only means that nothing can be read now. */
static int
sink_would_block(void)
{
#ifdef _WIN32
	int error;

	/* Counts a reset, a size overflow and an empty socket alike: the datagram is lost, the socket is fine. */
	error = WSAGetLastError();
	if (error == WSAEWOULDBLOCK)
		return 1;
	if (error == WSAECONNRESET)
		return 1;
	if (error == WSAENETRESET)
		return 1;
	if (error == WSAEMSGSIZE)
		return 1;

	/* Reports a real failure. */
	return 0;
#else
	/* Counts an empty socket and an interrupted call alike: nothing was lost. */
	if (errno == EAGAIN)
		return 1;
	if (errno == EWOULDBLOCK)
		return 1;
	if (errno == EINTR)
		return 1;

	/* Reports a real failure. */
	return 0;
#endif
}

/* Clamps a wanted size to what the protocol can carry and makes it even; 0 gives the fallback. */
static unsigned
sink_size(
	unsigned wanted,
	unsigned fallback)
{
	/* Uses the fallback when the caller has no wish. */
	if (wanted == 0U)
		return fallback;

	/* Keeps the wish within the limits. */
	if (wanted < SINK_SIZE_MIN)
		wanted = SINK_SIZE_MIN;
	if (wanted > SINK_SIZE_MAX)
		wanted = SINK_SIZE_MAX;

	/* Makes the size even, as the video encoder needs. */
	return (wanted + 1U) & ~1U;
}

/*
 * Sets the name, size and scale of an advertisement from the options and
 * encodes it; the key, nonce, device id and reply port are already in adv.
 */
static int
sink_build_adv(
	const struct netdisp_sink_options *options,
	struct netdisp_adv *adv,
	uint8_t *packet,
	size_t *length)
{
	const char *name;
	unsigned scale120;
	int status;

	/* Takes the caller's name, or the product's. */
	name = options->name;
	if (name == NULL || name[0] == '\0')
		name = SINK_DEFAULT_NAME;

	/* Takes the caller's scale, or 100%. */
	scale120 = options->scale120;
	if (scale120 == 0U)
		scale120 = SINK_DEFAULT_SCALE120;

	/* Sets the fields the options decide. */
	adv->pref_width = (uint16_t)sink_size(options->width, SINK_DEFAULT_WIDTH);
	adv->pref_height = (uint16_t)sink_size(options->height, SINK_DEFAULT_HEIGHT);
	adv->pref_scale120 = (uint16_t)scale120;
	snprintf(adv->device_name, sizeof(adv->device_name), "%s", name);

	/* Encodes the advertisement into the bytes sent. */
	status = netdisp_adv_encode(adv, packet, NETDISP_ADV_MAX_LEN, length);
	if (status != 0)
		return -1;

	/* Succeeded: the packet holds the advertisement. */
	return 0;
}

/* Lists the up, non-loopback IPv4 interfaces with their addresses and netmasks; returns how many. */
static unsigned
sink_interfaces(
	nd_sock_t sock,
	struct sink_interface *list,
	unsigned capacity)
{
	unsigned count;
#ifdef _WIN32
	INTERFACE_INFO interfaces[32];
	DWORD returned;
	DWORD total;
	DWORD i;
	u_long flags;
	int status;
#else
	struct ifaddrs *first;
	struct ifaddrs *entry;
	int status;

	(void)sock;
#endif

	count = 0U;

#ifdef _WIN32
	/* Asks Winsock for the interface list. */
	returned = 0;
	status = WSAIoctl(sock, SIO_GET_INTERFACE_LIST, NULL, 0, interfaces, sizeof(interfaces), &returned, NULL, NULL);
	if (status != 0)
		return 0U;

	/* Keeps each interface that is up, not loopback, and IPv4. */
	total = returned / (DWORD)sizeof(INTERFACE_INFO);
	for (i = 0;
	     i < total && count < capacity;
	     i++) {
		flags = interfaces[i].iiFlags;
		if ((flags & IFF_UP) == 0)
			continue;
		if ((flags & IFF_LOOPBACK) != 0)
			continue;
		if (interfaces[i].iiAddress.Address.sa_family != AF_INET)
			continue;
		if (interfaces[i].iiNetmask.Address.sa_family != AF_INET)
			continue;

		list[count].address = interfaces[i].iiAddress.AddressIn.sin_addr.s_addr;
		list[count].netmask = interfaces[i].iiNetmask.AddressIn.sin_addr.s_addr;
		count++;
	}
#else
	/* Asks the system for the interface list. */
	first = NULL;
	status = getifaddrs(&first);
	if (status != 0 || first == NULL)
		return 0U;

	/* Keeps each interface that is up, not loopback, and IPv4. */
	for (entry = first;
	     entry != NULL && count < capacity;
	     entry = entry->ifa_next) {
		if (entry->ifa_addr == NULL || entry->ifa_netmask == NULL)
			continue;
		if ((entry->ifa_flags & IFF_UP) == 0)
			continue;
		if ((entry->ifa_flags & IFF_LOOPBACK) != 0)
			continue;
		if (entry->ifa_addr->sa_family != AF_INET)
			continue;
		if (entry->ifa_netmask->sa_family != AF_INET)
			continue;

		list[count].address = ((const struct sockaddr_in *)entry->ifa_addr)->sin_addr.s_addr;
		list[count].netmask = ((const struct sockaddr_in *)entry->ifa_netmask)->sin_addr.s_addr;
		count++;
	}

	/* Frees the system's list. */
	freeifaddrs(first);
#endif

	/* Reports how many interfaces were kept. */
	return count;
}

/* Works out an interface's directed broadcast address; returns 0 when it has none that adds to 255.255.255.255. */
static int
sink_directed_broadcast(
	const struct sink_interface *interface,
	uint32_t *broadcast)
{
	uint32_t directed;

	/* Sets the host bits of the address. */
	directed = interface->address | ~interface->netmask;

	/* Skips an address that is the limited broadcast address or nothing. */
	if (directed == htonl(INADDR_BROADCAST))
		return 0;
	if (directed == 0U)
		return 0;

	/* Succeeded: the address is a directed broadcast address. */
	*broadcast = directed;

	return 1;
}

/* Sends one datagram to an IPv4 address (network order) and a port (host order); a failure is ignored, the next advertisement retries. */
static void
sink_send_to(
	nd_sock_t sock,
	const uint8_t *packet,
	size_t length,
	uint32_t address,
	uint16_t port)
{
	struct sockaddr_in destination;

	/* Addresses the datagram. */
	memset(&destination, 0, sizeof(destination));
	destination.sin_family = AF_INET;
	destination.sin_addr.s_addr = address;
	destination.sin_port = htons(port);

	/* Sends it. */
	(void)sendto(sock, (const char *)packet, (int)length, 0, (const struct sockaddr *)&destination, sizeof(destination));
}

/* Appends an IPv4 address (network order) to a text after a separator, when it fits. */
static void
sink_append_address(
	char *out,
	size_t size,
	size_t *offset,
	uint32_t address,
	const char *separator)
{
	struct in_addr in;
	char text[32];
	const char *converted;
	int written;

	/* Writes the address as dotted decimal. */
	in.s_addr = address;
	converted = inet_ntop(AF_INET, &in, text, sizeof(text));
	if (converted == NULL)
		return;

	/* Leaves the text as it is when the address and the separator do not fit. */
	if (*offset + strlen(separator) + strlen(text) + 1U > size)
		return;

	/* Appends the separator and the address. */
	written = snprintf(out + *offset, size - *offset, "%s%s", separator, text);
	if (written > 0)
		*offset += (size_t)written;
}
