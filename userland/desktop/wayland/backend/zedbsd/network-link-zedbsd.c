/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The network's details for Settings (KL_VERSION 11):
 * the interfaces as the kernel reports them (their addresses, hardware
 * addresses and the bytes they carried), the DNS servers of
 * /etc/resolv.conf, and the keys of the Wi-Fi networks the user saves.
 *
 * The interfaces are read with the socket ioctls ifconfig uses; the keys
 * go into the credential store "net wifi key" writes
 * (userland/base/net/wifi-store.c), which the daemon reads when it is told
 * the saved networks changed.  Nothing here speaks to the daemon or waits
 * for it.
 *
 * A wired interface (not the loopback, not a radio "wlan...")
 * also says how it is configured, as net.conf names it (an interface it
 * does not name takes DHCP, as networkd's wired policy gives it), and the
 * router of the default route through it.
 *
 * Every interface also says its IPv6 addresses (SIOCGIFADDRS_IN6, as
 * ifconfig lists them) and the router of its IPv6 default route
 * (SIOCGRTENTRY_IN6, as route lists them), the routes networkd made from
 * the Router Advertisements; both are queries anyone may make.
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include "userland/base/net/netconf.h"
#include "userland/base/net/wifi-store.h"

#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <net/route.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <uapi/wlan.h>
#include <unistd.h>

/* The file the resolver reads its servers from. */
#define LINK_RESOLV_CONF "/etc/resolv.conf"

/* The longest line of the resolver's file that is read. */
#define LINK_LINE_MAX 256U

static void link_read(int descriptor, const char *name, struct kl_backend_network_link *link);
static unsigned link_wireless(int descriptor, const char *name);
static int link_request(int descriptor, const char *name, unsigned long command, struct ifreq *request);
static void link_address(const struct ifreq *request, char *text, size_t size);
static void link_wired(int descriptor, struct kl_backend_network_link *links, size_t count);
static unsigned link_wired_mode(const struct netconf *configuration, const char *name);
static void link_router(int descriptor, struct kl_backend_network_link *link);
static void link_inet6(int descriptor, struct kl_backend_network_link *link);
static void link_inet6_add(struct kl_backend_network_link *link, const struct in6_ifaddr_entry *entry);
static void link_routers6(int descriptor, struct kl_backend_network_link *links, size_t count);

/*
 * Copies up to capacity interfaces and returns how many there are (0 when they cannot be read).
 */
size_t
kl_backend_network_get_links(
	struct kl_backend_network_link *links,
	size_t capacity)
{
	struct ifconf config;
	struct ifreq *requests;
	size_t count;
	size_t filled;
	size_t index;
	int descriptor;
	int status;

	/* A socket to ask the kernel through. */
	descriptor = socket(AF_INET, SOCK_DGRAM, 0);
	if (descriptor < 0)
		return 0;

	/* How much room the list of interfaces needs. */
	memset(&config, 0, sizeof(config));
	status = ioctl(descriptor, SIOCGIFCONF, &config);
	if (status != 0 || config.ifc_len == 0U) {
		(void)close(descriptor);
		return 0;
	}

	/* The list itself. */
	requests = malloc(config.ifc_len);
	if (requests == NULL) {
		(void)close(descriptor);
		return 0;
	}

	/* The kernel fills it. */
	config.ifc_buf = (uint64_t)(uintptr_t)requests;
	status = ioctl(descriptor, SIOCGIFCONF, &config);
	if (status != 0) {
		free(requests);
		(void)close(descriptor);
		return 0;
	}

	/* Each interface, as many as fit. */
	count = config.ifc_len / sizeof(requests[0]);
	for (index = 0; index < count && index < capacity; index++)
		link_read(descriptor, requests[index].ifr_name, &links[index]);

	/* How the wired ones that fit are configured. */
	filled = count;
	if (filled > capacity)
		filled = capacity;
	link_wired(descriptor, links, filled);

	/* The routers of their IPv6 default routes. */
	link_routers6(descriptor, links, filled);

	/* The list and the socket go. */
	free(requests);
	(void)close(descriptor);

	/* Succeeded: the number of interfaces. */
	return count;
}

/*
 * Copies up to capacity DNS servers of /etc/resolv.conf (its nameserver lines, dotted IPv4) and returns how many were copied.
 */
size_t
kl_backend_network_get_dns(
	char (*servers)[KL_BACKEND_NETWORK_ADDRESS_MAX],
	size_t capacity)
{
	char line[LINK_LINE_MAX];
	char word[32];
	char address[KL_BACKEND_NETWORK_ADDRESS_MAX + 16U];
	struct in_addr parsed;
	FILE *file;
	size_t count;
	char *read;
	int fields;
	int differs;
	int valid;

	/* A machine without the file has no servers. */
	file = fopen(LINK_RESOLV_CONF, "r");
	if (file == NULL)
		return 0;

	/* Each line that names a server, until the room is used up. */
	count = 0;
	for (;;) {
		read = fgets(line, sizeof(line), file);
		if (read == NULL || count == capacity)
			break;

		/* Only "nameserver ADDRESS" names a server. */
		fields = sscanf(line, "%31s %31s", word, address);
		if (fields != 2)
			continue;

		/* Ignores resolver options that do not name a DNS server. */
		differs = strcmp(word, "nameserver");
		if (differs != 0)
			continue;

		/* Only an IPv4 address is shown. */
		valid = inet_pton(AF_INET, address, &parsed);
		if (valid != 1)
			continue;

		/* The server. */
		(void)snprintf(servers[count], KL_BACKEND_NETWORK_ADDRESS_MAX, "%s", address);
		count++;
	}

	/* The file goes. */
	(void)fclose(file);

	/* Succeeded: the servers found. */
	return count;
}

/*
 * Saves the key of a Wi-Fi network in the user's credential store, to be joined by itself from then on.
 *
 * Returns 0 or an errno value.
 */
int
kl_backend_network_save_key(
	const char *ssid,
	const char *key)
{
	char diagnostic[WIFI_CONF_DIAGNOSTIC_MAX];
	size_t ssid_length;
	size_t key_length;
	int save_status;
	int error;

	/* An SSID of one to 32 bytes, and a key of 8 to 63 characters. */
	if (ssid == NULL || key == NULL)
		return EINVAL;

	/* Refuses an empty SSID or one too long for the credential protocol. */
	ssid_length = strlen(ssid);
	if (ssid_length == 0 || ssid_length > KL_BACKEND_NETWORK_SSID_MAX - 1U)
		return EINVAL;

	/* Refuses a key outside the saved passphrase range. */
	key_length = strlen(key);
	if (key_length < KL_BACKEND_NETWORK_KEY_MIN || key_length > KL_BACKEND_NETWORK_KEY_MAX)
		return EINVAL;

	/* The store of the user this process runs as (joined automatically from now on). */
	diagnostic[0] = '\0';
	save_status = wifi_store_set_key_for_effective_user(ssid, key, 1, diagnostic, sizeof(diagnostic));
	error = errno;

	/* The diagnostic may quote the store's lines; it is not kept. */
	wifi_conf_explicit_clear(diagnostic, sizeof(diagnostic));

	/* A store that refused reports why. */
	if (save_status != 0) {
		/* Gives a refused store operation an errno even when it supplied none. */
		if (error == 0)
			error = EIO;
		return error;
	}

	/* Succeeded: the key is saved. */
	return 0;
}

/*
 * Saves a key as a profile the automatic search does not join, and keeps what it replaced.
 *
 * The join that follows decides: commit_key keeps the key and makes it automatic, rollback_key puts the store back.
 *
 * Returns 0 or an errno value.
 */
int
kl_backend_network_stage_key(
	const char *ssid,
	const char *key,
	struct kl_backend_network_undo *undo)
{
	char diagnostic[WIFI_CONF_DIAGNOSTIC_MAX];
	struct wifi_store_undo previous;
	size_t ssid_length;
	size_t key_length;
	int stage_status;
	int error;

	/* An SSID of one to 32 bytes, a key of 8 to 63 characters, and a place for what is replaced. */
	if (ssid == NULL || key == NULL || undo == NULL)
		return EINVAL;
	ssid_length = strlen(ssid);
	if (ssid_length == 0 || ssid_length > KL_BACKEND_NETWORK_SSID_MAX - 1U)
		return EINVAL;
	key_length = strlen(key);
	if (key_length < KL_BACKEND_NETWORK_KEY_MIN || key_length > KL_BACKEND_NETWORK_KEY_MAX)
		return EINVAL;

	/* The store of the user this process runs as. */
	diagnostic[0] = '\0';
	memset(&previous, 0, sizeof(previous));
	stage_status = wifi_store_stage_for_effective_user(ssid, key, &previous, diagnostic, sizeof(diagnostic));
	error = errno;

	/* The diagnostic may quote the store's lines; it is not kept. */
	wifi_conf_explicit_clear(diagnostic, sizeof(diagnostic));

	/* A store that refused reports why. */
	if (stage_status != 0) {
		wifi_store_undo_clear(&previous);
		if (error == 0)
			error = EIO;
		return error;
	}

	/* What was replaced goes to the caller, who wipes it. */
	memset(undo, 0, sizeof(*undo));
	undo->existed = 0U;
	if (previous.existed)
		undo->existed = 1U;
	undo->automatic = 0U;
	if (previous.automatic)
		undo->automatic = 1U;
	(void)snprintf(undo->key, sizeof(undo->key), "%s", previous.passphrase);
	wifi_store_undo_clear(&previous);

	/* Succeeded: the key is saved for the join. */
	return 0;
}

/*
 * Makes a staged key automatic once the join worked.
 *
 * Returns 0 or an errno value.
 */
int
kl_backend_network_commit_key(
	const char *ssid)
{
	char diagnostic[WIFI_CONF_DIAGNOSTIC_MAX];
	int status;
	int error;

	/* A network to commit. */
	if (ssid == NULL || ssid[0] == '\0' || strlen(ssid) > KL_BACKEND_NETWORK_SSID_MAX - 1U)
		return EINVAL;

	/* The store of the user this process runs as. */
	diagnostic[0] = '\0';
	status = wifi_store_commit_for_effective_user(ssid, diagnostic, sizeof(diagnostic));
	error = errno;
	wifi_conf_explicit_clear(diagnostic, sizeof(diagnostic));
	if (status != 0) {
		if (error == 0)
			error = EIO;
		return error;
	}

	/* Succeeded: the key is joined by itself from now on. */
	return 0;
}

/*
 * Puts the store back as a staged key found it, once the join failed.
 *
 * Returns 0 or an errno value.
 */
int
kl_backend_network_rollback_key(
	const char *ssid,
	const struct kl_backend_network_undo *undo)
{
	char diagnostic[WIFI_CONF_DIAGNOSTIC_MAX];
	struct wifi_store_undo previous;
	int status;
	int error;

	/* A network, and the record of what was replaced. */
	if (ssid == NULL || undo == NULL || ssid[0] == '\0' || strlen(ssid) > KL_BACKEND_NETWORK_SSID_MAX - 1U)
		return EINVAL;

	/* The record in the store's own form (wiped after use). */
	memset(&previous, 0, sizeof(previous));
	previous.existed = undo->existed != 0U;
	previous.automatic = undo->automatic != 0U;
	(void)snprintf(previous.passphrase, sizeof(previous.passphrase), "%s", undo->key);

	/* The store of the user this process runs as. */
	diagnostic[0] = '\0';
	status = wifi_store_rollback_for_effective_user(ssid, &previous, diagnostic, sizeof(diagnostic));
	error = errno;
	wifi_store_undo_clear(&previous);
	wifi_conf_explicit_clear(diagnostic, sizeof(diagnostic));
	if (status != 0) {
		if (error == 0)
			error = EIO;
		return error;
	}

	/* Succeeded: the store is as it was before the key was tried. */
	return 0;
}

/*
 * Removes the saved key of a Wi-Fi network from the user's credential store.
 *
 * Returns 0 or an errno value.
 */
int
kl_backend_network_forget_key(
	const char *ssid)
{
	char diagnostic[WIFI_CONF_DIAGNOSTIC_MAX];
	int status;
	int error;

	/* A network to forget. */
	if (ssid == NULL || ssid[0] == '\0' || strlen(ssid) > KL_BACKEND_NETWORK_SSID_MAX - 1U)
		return EINVAL;

	/* The store of the user this process runs as. */
	diagnostic[0] = '\0';
	status = wifi_store_forget_for_effective_user(ssid, diagnostic, sizeof(diagnostic));
	error = errno;
	wifi_conf_explicit_clear(diagnostic, sizeof(diagnostic));
	if (status != 0) {
		if (error == 0)
			error = EIO;
		return error;
	}

	/* Succeeded: the network is no longer saved. */
	return 0;
}

/*
 * Copies up to capacity SSIDs the user has saved keys for (as text) and returns how many there are; the keys themselves never leave the store.
 */
size_t
kl_backend_network_get_saved(
	char (*ssids)[KL_BACKEND_NETWORK_SSID_MAX],
	size_t capacity)
{
	char diagnostic[WIFI_CONF_DIAGNOSTIC_MAX];
	struct wifi_conf_model *model;
	const struct wifi_conf_profile *profile;
	size_t count;
	size_t index;
	size_t length;
	int load_status;

	/* The model is large, and holds keys: it is allocated and wiped. */
	model = malloc(sizeof(*model));
	if (model == NULL)
		return 0;

	/* Initializes the model before reading the credential store. */
	wifi_conf_model_init(model);

	/* The user's store; a missing one has no networks. */
	diagnostic[0] = '\0';
	load_status = wifi_store_load_for_effective_user(model, diagnostic, sizeof(diagnostic));
	wifi_conf_explicit_clear(diagnostic, sizeof(diagnostic));
	if (load_status != 0) {
		wifi_conf_model_clear(model);
		free(model);
		return 0;
	}

	/* Each network's SSID, as many as fit. */
	count = model->profile_count;
	for (index = 0; index < count && index < capacity; index++) {
		/* Bounds the copied public SSID without exposing its saved key. */
		profile = &model->profiles[index];
		length = profile->ssid_length;
		if (length > KL_BACKEND_NETWORK_SSID_MAX - 1U)
			length = KL_BACKEND_NETWORK_SSID_MAX - 1U;

		/* Publishes one terminated SSID in the caller's bounded list. */
		memcpy(ssids[index], profile->ssid, length);
		ssids[index][length] = '\0';
	}

	/* The keys are wiped with the model. */
	wifi_conf_model_clear(model);
	free(model);

	/* Succeeded: the number of saved networks. */
	return count;
}

/* Reads one interface's flags, addresses, hardware address, MTU and counters; what cannot be read stays empty. */
static void
link_read(
	int descriptor,
	const char *name,
	struct kl_backend_network_link *link)
{
	struct ifreq request;
	int error;

	/* The name, and nothing known yet. */
	memset(link, 0, sizeof(*link));
	(void)snprintf(link->name, sizeof(link->name), "%s", name);

	/* Up, the link there, and the loopback. */
	error = link_request(descriptor, name, SIOCGIFFLAGS, &request);
	if (error == 0) {
		/* Marks interfaces enabled by their administrative configuration. */
		if ((request.ifr_flags & IFF_UP) != 0)
			link->up = 1;

		/* Marks interfaces with a live physical link. */
		if ((request.ifr_flags & IFF_RUNNING) != 0)
			link->running = 1;

		/* Marks the local loopback interface independently of link state. */
		if ((request.ifr_flags & IFF_LOOPBACK) != 0)
			link->loopback = 1;
	}

	/* The MTU. */
	error = link_request(descriptor, name, SIOCGIFMTU, &request);
	if (error == 0 && request.ifr_mtu > 0)
		link->mtu = (unsigned)request.ifr_mtu;

	/* The hardware address. */
	error = link_request(descriptor, name, SIOCGIFHWADDR, &request);
	if (error == 0)
		memcpy(link->hardware, request.ifr_hwaddr, sizeof(link->hardware));

	/* The IPv4 address, and its netmask when it has one. */
	error = link_request(descriptor, name, SIOCGIFADDR, &request);
	if (error == 0)
		link_address(&request, link->address, sizeof(link->address));

	/* Reads a netmask only as a display attribute of an assigned address. */
	error = link_request(descriptor, name, SIOCGIFNETMASK, &request);
	if (error == 0 && link->address[0] != '\0')
		link_address(&request, link->netmask, sizeof(link->netmask));

	/* The IPv6 addresses. */
	link_inet6(descriptor, link);

	/* A radio: the kernel answers its Wi-Fi status, or says it has Wi-Fi but cannot answer now. */
	link->wireless = link_wireless(descriptor, name);

	/* The bytes received and sent, and the link's speed the driver last heard. */
	error = link_request(descriptor, name, SIOCGIFSTATS, &request);
	if (error == 0) {
		link->received_bytes = request.ifr_data.ifi_ibytes;
		link->sent_bytes = request.ifr_data.ifi_obytes;
		link->link_mbps = request.ifr_data.ifi_link_mbps;
	}

	/* Succeeded: the interface holds every available attribute. */
	return;
}

/*
 * Tells whether an interface is a radio: the kernel's Wi-Fi
 * status request (a query anyone may make) succeeds, or fails otherwise
 * than "not supported" (a Wi-Fi interface stopping); any other interface
 * answers EOPNOTSUPP.  Returns 1 or 0.
 */
static unsigned
link_wireless(
	int descriptor,
	const char *name)
{
	struct wlan_status_request status;
	int error;
	int status_error;

	/* The interface's Wi-Fi status. */
	memset(&status, 0, sizeof(status));
	(void)snprintf(status.ifr_name, sizeof(status.ifr_name), "%s", name);
	status.version = WLAN_ABI_VERSION;
	status.size = sizeof(status);
	error = ioctl(descriptor, SIOCGWLANSTATUS, &status);
	status_error = errno;

	/* Answered: a radio. */
	if (error == 0)
		return 1U;

	/* Not a radio, or gone. */
	if (status_error == EOPNOTSUPP || status_error == ENODEV || status_error == ENXIO)
		return 0U;

	/* Succeeded: a radio that cannot answer now. */
	return 1U;
}

/* Asks the kernel one thing of an interface; returns 0 or -1. */
static int
link_request(
	int descriptor,
	const char *name,
	unsigned long command,
	struct ifreq *request)
{
	int status;

	/* The request names the interface. */
	memset(request, 0, sizeof(*request));
	(void)snprintf(request->ifr_name, sizeof(request->ifr_name), "%s", name);

	/* The kernel's answer. */
	status = ioctl(descriptor, command, request);
	if (status != 0)
		return -1;

	/* Succeeded: the request holds the answer. */
	return 0;
}

/* Writes an answer's IPv4 address as dotted text, or nothing for the unset address. */
static void
link_address(
	const struct ifreq *request,
	char *text,
	size_t size)
{
	const struct sockaddr_in *address;
	const char *written;

	/* Nothing yet. */
	text[0] = '\0';

	/* The unset address is no address. */
	address = (const struct sockaddr_in *)&request->ifr_addr;
	if (address->sin_addr.s_addr == 0U)
		return;

	/* The dotted text. */
	written = inet_ntop(AF_INET, &address->sin_addr, text, (socklen_t)size);
	if (written == NULL)
		text[0] = '\0';

	/* Succeeded: the output holds the dotted address or remains empty. */
	return;
}

/*
 * Gives each wired interface of the list how it is configured and the
 * router of the default route through it.
 */
static void
link_wired(
	int descriptor,
	struct kl_backend_network_link *links,
	size_t count)
{
	struct netconf *configuration;
	char error[160];
	size_t index;
	int loaded;

	/* net.conf, when it can be read (without it every wired interface takes DHCP). */
	configuration = calloc(1, sizeof(*configuration));
	loaded = -1;
	if (configuration != NULL)
		loaded = netconf_load(NETCONF_PATH, configuration, error, sizeof(error));

	/* Each wired interface. */
	for (index = 0; index < count; index++) {
		if (links[index].loopback || links[index].wireless)
			continue;
		links[index].wired_mode = KL_BACKEND_WIRED_DHCP;
		if (loaded == 0)
			links[index].wired_mode = link_wired_mode(configuration, links[index].name);
		link_router(descriptor, &links[index]);
	}

	/* The configuration read goes. */
	free(configuration);
}

/* Tells how net.conf configures an interface: DHCP, a static address, or not known (disabled). */
static unsigned
link_wired_mode(
	const struct netconf *configuration,
	const char *name)
{
	const struct netconf_interface *item;
	size_t index;
	int differs;

	/* The interface's entry. */
	for (index = 0; index < configuration->interface_count; index++) {
		item = &configuration->interfaces[index];
		differs = strcmp(item->name, name);
		if (differs != 0)
			continue;

		/* Disabled, DHCP, or a static address. */
		if (item->enabled_set && !item->enabled)
			return KL_BACKEND_WIRED_UNKNOWN;
		if (item->dhcp)
			return KL_BACKEND_WIRED_DHCP;
		if (item->address_count != 0U)
			return KL_BACKEND_WIRED_STATIC;
		return KL_BACKEND_WIRED_UNKNOWN;
	}

	/* Not named: DHCP, as the wired policy gives it. */
	return KL_BACKEND_WIRED_DHCP;
}

/* Finds the router of the default route through an interface (none: empty). */
static void
link_router(
	int descriptor,
	struct kl_backend_network_link *link)
{
	const struct sockaddr_in *destination;
	const struct sockaddr_in *mask;
	const struct sockaddr_in *gateway;
	struct rtentry route;
	struct ifreq request;
	const char *shown;
	uint32_t ifindex;
	int status;
	int error;

	/* The interface's index. */
	link->router[0] = '\0';
	error = link_request(descriptor, link->name, SIOCGIFINDEX, &request);
	if (error != 0)
		return;
	ifindex = (uint32_t)request.ifr_ifindex;

	/* Each route, until the default through this interface (the kernel says ENOENT past the last). */
	memset(&route, 0, sizeof(route));
	for (route.rt_index = 0;; route.rt_index++) {
		status = ioctl(descriptor, SIOCGRTENTRY, &route);
		if (status != 0)
			return;
		destination = (const struct sockaddr_in *)&route.rt_dst;
		mask = (const struct sockaddr_in *)&route.rt_genmask;
		if (destination->sin_addr.s_addr != 0 || mask->sin_addr.s_addr != 0 || route.rt_ifindex != ifindex)
			continue;

		/* Its router, as text. */
		gateway = (const struct sockaddr_in *)&route.rt_gateway;
		shown = inet_ntop(AF_INET, &gateway->sin_addr, link->router, sizeof(link->router));
		if (shown == NULL)
			link->router[0] = '\0';
		return;
	}
}

/*
 * Reads an interface's IPv6 addresses as "ADDRESS/LENGTH": the global ones
 * first, then the link-local ones, as many as the link has room for; a
 * duplicated one (that the interface does not use) is left out.
 */
static void
link_inet6(
	int descriptor,
	struct kl_backend_network_link *link)
{
	struct in6_ifaddrs list;
	const struct in6_ifaddr_entry *entry;
	unsigned count;
	unsigned index;
	int local;
	int pass;
	int status;

	/* The interface's addresses; one without IPv6 has none. */
	memset(&list, 0, sizeof(list));
	(void)snprintf(list.ifa_name, sizeof(list.ifa_name), "%s", link->name);
	status = ioctl(descriptor, SIOCGIFADDRS_IN6, &list);
	if (status != 0)
		return;
	count = list.ifa_count;
	if (count > IN6_IFADDRS_MAX)
		count = IN6_IFADDRS_MAX;

	/* The global ones in the first pass, the link-local ones in the second. */
	for (pass = 0; pass < 2; pass++) {
		for (index = 0; index < count; index++) {
			entry = &list.ifa_list[index];
			local = IN6_IS_ADDR_LINKLOCAL(&entry->ife_addr) ? 1 : 0;
			if (local != pass || (entry->ife_flags & IN6_IFF_DUPLICATED) != 0U)
				continue;
			link_inet6_add(link, entry);
		}
	}
}

/* Adds one IPv6 address to an interface as "ADDRESS/LENGTH", while it has room. */
static void
link_inet6_add(
	struct kl_backend_network_link *link,
	const struct in6_ifaddr_entry *entry)
{
	char text[INET6_ADDRSTRLEN];
	const char *written;

	/* No room left. */
	if (link->inet6_count >= KL_BACKEND_NETWORK_INET6_COUNT)
		return;

	/* The address as text, and its prefix length. */
	written = inet_ntop(AF_INET6, &entry->ife_addr, text, sizeof(text));
	if (written == NULL)
		return;
	(void)snprintf(link->inet6[link->inet6_count], sizeof(link->inet6[0]), "%s/%u", text, (unsigned)entry->ife_prefixlen);
	link->inet6_count++;
}

/*
 * Gives each interface of the list the router of its IPv6 default route
 * (none: empty), from one reading of the IPv6 routes.
 */
static void
link_routers6(
	int descriptor,
	struct kl_backend_network_link *links,
	size_t count)
{
	struct in6_rtentry route;
	struct ifreq request;
	const char *shown;
	uint32_t ifindex;
	size_t index;
	int status;
	int error;

	/* Each route, until the kernel says ENOENT past the last. */
	memset(&route, 0, sizeof(route));
	for (route.rt6_index = 0;; route.rt6_index++) {
		status = ioctl(descriptor, SIOCGRTENTRY_IN6, &route);
		if (status != 0)
			return;

		/* Only a default route through a router. */
		if (route.rt6_prefixlen != 0U || !IN6_IS_ADDR_UNSPECIFIED(&route.rt6_dst) || (route.rt6_flags & RTF_GATEWAY) == 0U)
			continue;

		/* The interface it goes through, the first default route of each kept. */
		for (index = 0; index < count; index++) {
			if (links[index].router6[0] != '\0')
				continue;
			error = link_request(descriptor, links[index].name, SIOCGIFINDEX, &request);
			if (error != 0)
				continue;
			ifindex = (uint32_t)request.ifr_ifindex;
			if (ifindex != route.rt6_ifindex)
				continue;

			/* Its router, as text. */
			shown = inet_ntop(AF_INET6, &route.rt6_gateway, links[index].router6, sizeof(links[index].router6));
			if (shown == NULL)
				links[index].router6[0] = '\0';
			break;
		}
	}
}
