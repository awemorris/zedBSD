# Networking Architecture

Status: current

This document describes the networking architecture of zedBSD: the kernel network
stack, the `networkd` management daemon, and the relationships between the
administrative tools `/sbin/net`, `/sbin/ifconfig`, and `/sbin/wifi`.

---

## 1. Architectural Layers

```
+--------------------------------------------------------------------------+
| Userland CLI Tools                                                       |
|                                                                          |
|   /sbin/net                      /sbin/ifconfig          /sbin/wifi      |
|   (High-level declarative/       (Low-level socket       (Low-level      |
|    transactional CLI)             ioctls)                 802.11 ioctls) |
+--------------------------------------------------------------------------+
         |                                |                       |
         | UNIX Domain Socket             |                       |
         | /run/networkd.sock             |                       |
         v                                |                       |
+------------------------------------+    |                       |
| networkd (System Network Daemon)   |    |                       |
|   - Link carrier monitoring        |    |                       |
|   - Managed LAN & WLAN engine      |    |                       |
|   - DHCPv4, DHCPv6 & SLAAC         |    |                       |
|   - /etc/resolv.conf publication   |    |                       |
+------------------------------------+    |                       |
         |                                |                       |
         +--------------------------------+-----------------------+
                                          |
                                          | Socket ioctl / devfs
                                          v
+--------------------------------------------------------------------------+
| Kernel Network Stack (src/kern/net/)                                     |
|   - IPv4 / IPv6 protocol engines, ARP, ICMP, TCP, UDP                    |
|   - Routing tables, interface queues, loopback                           |
|   - Network Device Drivers: Ethernet, USB CDC, Wi-Fi                     |
+--------------------------------------------------------------------------+
```

The networking system cleanly separates low-level interface operations from
system-wide automation and policy:

1. **Kernel Subsystem (`src/kern/net/`)**:
   Implements network sockets, packet buffers, protocol handling (IPv4, IPv6,
   TCP, UDP), routing tables, and device drivers for Ethernet and Wi-Fi.
2. **System Network Daemon (`networkd`)**:
   Runs as a background daemon (`/sbin/networkd`). It monitors physical link
   states, runs DHCP/SLAAC lease engines, automatically associates with known
   Wi-Fi networks, and updates system DNS resolvers.
3. **Control Interfaces (`/sbin/net`, `/sbin/ifconfig`, `/sbin/wifi`)**:
   Offer distinct levels of abstraction for automated scripts, administrative
   policy, and low-level debugging.

### 1.1 IPv4 Route Choice With Cable and Wi-Fi on One Subnet

A machine plugged into a network by cable and joined to the same network by
Wi-Fi has an address on each interface and a connected route to the same
prefix through each.  The kernel's IPv4 routing table
([`route.c`](../../src/kern/net/route.c)) chooses as follows:

- **Longest prefix first.**  A more specific route wins whatever its device.
- **Wired before Wi-Fi between equal prefixes.**  A route through a device
  without `NET_DEVICE_CAP_WLAN` wins over one through a Wi-Fi device; between
  two of the same kind the older route stays.  This is the same preference
  `networkd` applies to the default route and the resolver (a wired
  connection is preferred to Wi-Fi), applied to the connected routes the
  kernel adds itself, so the machine's own new connections go by cable.
- **An answer leaves by the interface that holds its source.**  A packet from
  one of the machine's addresses (a TCP connection accepted on a listener of
  every address, a connected UDP socket, a TCP reset) takes a route of the
  interface that holds that address when it has one to the peer, and only
  otherwise any route (`route_lookup_source_ref`).  The source of such a packet
  is always the connection's own address, never the address of whichever
  device sends it.  So a connection to the cable's address and one to the
  Wi-Fi's address both work while both links are up.  ICMP echo replies
  already leave by the device the request came in on.

### 1.2 Realtek PCI Express Ethernet Drivers

Two drivers serve Realtek's PCI Express Ethernet controllers:

| Driver | Controllers | Interfaces | Speed |
| --- | --- | --- | --- |
| [`rtl8125.c`](../../src/drivers/ethernet/rtl8125.c) | RTL8125, RTL8126, RTL8127 | `rge0`, `rge1`, ... | 2.5, 5, 10 Gbit/s |
| [`rtl8168.c`](../../src/drivers/ethernet/rtl8168.c) | RTL8111/8168 (the RTL8168H version) | `re0`, `re1`, ... | 1 Gbit/s |

They bind by PCI device number (0x8125, 0x8126, 0x8127 and 0x8168 of vendor
0x10ec), so a controller is never claimed by both.  The split follows the BSDs'
`rge(4)` and `re(4)` rather than Linux's single `r8169`: the two generations
differ in the hot path, not only in their set-up.

- **Descriptors**: 32 bytes for the RTL8125 family as `rtl8125.c` drives it,
  16 bytes for the RTL8168, with the checksum request and the transport
  header's offset in different places.
- **Interrupts**: 32-bit mask and status registers against 16-bit ones.
- **Transmit doorbell**: a 16-bit register at 0x90 against the 8-bit TxPoll
  register at 0x38 (where the RTL8125 has its interrupt mask).
- **Registers and windows**: the RTL8168H has a 4 KiB register BAR, reaches
  its FIFO and pause settings through the ERI window, and has no multi-gigabit
  PHY steps or MAC MCU patches.

Folding both into one file would put a generation test or an indirect call
on every frame of `rge0` and change the RTL8125 and RTL8126 paths, which
could not then be re-verified on every variant.  The cost of two files
is similar code in two places; to keep it cheap the ring and link functions of
`rtl8168.c` carry the same names, the same order and the same comment shapes
as in `rtl8125.c` (`prepare_rings`, `arm_rx_slot`, `reclaim_tx`,
`receive_frames`, `take_tx_done_locked`, `start_link_thread`, `link_worker`,
`check_link`, `mii_read` and so on), so a fix to one is found in the other by
name and applied by comparing the two.  The accessors of the register windows
also carry the same names in both files (`phy_space_read`, `mac_space_read`,
`config_window_read` and `pcie_phy_read`, with their write forms and the
modify forms a file uses; `ext_mac_read` and `ext_mac_write` only in
`rtl8168.c`, whose RTL8168H has the ERI window), so a fix there is found
by the window.  What only one of them has: the RTL8125 family's PHY patch
mode, MAC MCU stop, multi-gig advertisement and profile; the RTL8168H's take-back from its firmware (OOB),
ERI window, PCI Express PHY table and chip-specific PHY and MAC values,
the restart of a stalled transmit ring, and the suspend and resume hooks.

Neither driver loads the PHY firmware (microcode) that the vendor's drivers
load: the RTL8168H links and carries traffic without it, as it does under the
BSDs' `re(4)`, and the RTL8125 family's driver applies its PHY steps from its
own tables.  A firmware file would need its licence accepted by the user.

Both drivers share the same contract with the stack:

- Frames are received and sent back to the free side in the network worker's
  poll, which the controller's interrupt (frames received) or the driver's
  link thread (every 20 ms) schedules; sent frames do not interrupt.
- A frame the transmit ring has no room for is refused with `ENOBUFS`.  The
  stack counts it as a queue drop (`tx_dropped`, not `tx_errors`), and TCP
  keeps the refused segment and the ones behind it and sends them again on the
  network worker's next pass (see the comment at the top of
  [`tcp.c`](../../src/kern/net/tcp.c)), so a refusal costs time, not data.
- Both offer `NET_DEVICE_CAP_TX_CSUM_IPV4_TCP`: the controller fills in the
  IPv4 header's and the TCP checksum; for a frame shorter than 60 bytes, which
  the driver pads in a copy, the driver computes them itself.  Received IPv4,
  TCP and UDP checksums the controller found right are marked on the packet.

---

## 2. The `networkd` Daemon

[`networkd`](../../userland/base/networkd/main.c) is responsible for automatic
network configuration without manual user intervention.

### 2.1 Core Responsibilities

- **Link State Detection**:
  Listens for kernel carrier status events. When an Ethernet cable is plugged in
  or a Wi-Fi link connects, `networkd` initiates address acquisition.
- **Dynamic Configuration (DHCP & SLAAC)**:
  Contains integrated lightweight clients for:
  - DHCPv4 ([`dhcp.c`](../../userland/base/net/dhcp.c))
  - DHCPv6 ([`dhcp6.c`](../../userland/base/net/dhcp6.c))
  - IPv6 Stateless Address Autoconfiguration ([`slaac.c`](../../userland/base/networkd/slaac.c))
- **Managed LAN**:
  Automatically brings up wired interfaces when a link carrier is detected,
  requests a DHCP lease, and configures the default gateway.
- **Managed WLAN**:
  Coordinates background scanning and automatic association with saved SSIDs
  stored in the encrypted/protected Wi-Fi profile store. A lost link is
  joined again on its own. A radio that is up but refuses its scans as down
  (`ENETDOWN`, as after its firmware stopped) first gets 15 seconds for its
  driver to start it again (the AX211 driver restarts its firmware after a
  failure). After that `networkd` takes the radio down and up, as Wi-Fi off and
  on does. The cycles are 10 seconds apart at first, and the gap doubles up
  to 5 minutes.
- **Diagnostics**:
  The daemon's diagnostic lines go to syslog (`/var/log/messages`). The record
  of each client admission stays on the standard error it was started with.
- **Dynamic DNS Resolver**:
  Consolidates nameservers received via DHCPv4 option 6 and IPv6 RDNSS options,
  atomically publishing them to `/etc/resolv.conf`.

### 2.2 The Default Route Between Interfaces

When more than one interface holds a DHCP lease with a router, `networkd`
chooses one of them to carry the default route and `/etc/resolv.conf`, and
withdraws the default routes of the others (`dhcpc` installs each lease's
route as it finishes, so without the choice the last lease would win).  The
rule is a pure function, `networkd_route_choose`
([`default-route.c`](../../userland/base/networkd/default-route.c)), given
each lease's kind, link, address, router and the order its lease came in:

1. Only an interface with an address, a router and a link counts.
2. A link that is up wins over one held through the grace of a lost carrier
   (about 5 s, in which a cable that comes back keeps its lease).  A pulled
   cable therefore hands the default over at once when another interface is
   up, and keeps it while it is the only one.
3. A wired interface wins over Wi-Fi: when an Ethernet link is up the
   default goes by it, when it is lost the default falls back to Wi-Fi, and
   when Ethernet is up again the default comes back to it.
4. Between two of a kind, the earlier lease wins.  A lease given up (the
   grace ended, the interface was taken down) and obtained again is a new
   one, so an interface that comes back does not take the default from the
   one that carried it meanwhile.  There is no right answer between two
   DHCP Ethernets; the first lease is kept as the simple and stable one.

The choice is made again on every lease that is obtained or given up, on
every carrier event, and every 2 s while more than one interface could
carry the default: `ifconfig down` on a driver that keeps its carrier across
a close (CDC ECM) raises no route-socket event, and the flags read then are
what show the link down.  An interface closed with `ifconfig down` and
brought up again before its grace ended is not taken down by `networkd` at
the end of the grace; it only gives up its address and waits for its
carrier.  Routes `networkd` did not record (an administrator's, a static
configuration's) are left alone.

What a wired lease carries is read when the lease is obtained: the default
route `dhcpc` put in and the resolver it wrote for the interface.  When the
table or `/etc/resolv.conf` no longer shows them as that lease's (the
default of an interface that did not carry it was withdrawn, or another
lease wrote the file since), they are made from the lease `dhcpc` recorded
for the interface, so that an interface that takes the default over later
brings its own router and name servers with it.

### 2.3 Daemon IPC (`/run/networkd.sock`)

`networkd` listens on a UNIX domain socket at `/run/networkd.sock`. Clients such
as `/sbin/net` and desktop status panels connect to:
- Query real-time interface states and active IP allocations.
- Subscribe to link change and scan completion events (`net watch`).
- Submit explicit connect, disconnect, or interface configuration requests.

---

## 3. Administrative Tooling: `/sbin/net` vs `/sbin/ifconfig` vs `/sbin/wifi`

| Feature / Aspect | `/sbin/net` | `/sbin/ifconfig` | `/sbin/wifi` |
| --- | :--- | :--- | :--- |
| **Level** | High-level / System Policy | Low-level / Imperative | Low-level / 802.11 Specific |
| **Communication** | `networkd` IPC socket | Kernel socket ioctls | Kernel WLAN ioctls |
| **Scope** | Persistent profiles, routing, Wi-Fi keys, DNS | Interface flags, IP/netmask, MTU | Raw scan, link status, raw passphrase connect |
| **Persistence** | Yes (`/etc/net.conf`, `/etc/wifi.conf`; a non-root user's keys go to `~/.wifi.conf`) | No (in-memory kernel state only) | No (immediate link state only) |
| **Target User** | System administrators, desktop scripts | Network developers, debuggers | Firmware debuggers, low-level testing |

---

### 3.1 The `/sbin/net` Command

[`/sbin/net`](../../userland/base/net/main.c) is the primary user and administrative
command. It supports both one-shot commands and an interactive configuration console.

#### Operational Commands

```bash
# Display all interfaces, carrier states, IP addresses, and routes
net show

# Display details for a specific interface
net show eth0

# Stream live network state change events
net watch

# Bring interfaces up or down through networkd
net up eth0
net down eth0

# Request a DHCP lease on an interface
net dhcp eth0 --timeout=10

# Set a static IPv4 address and netmask
net static eth0 ipv4 192.168.1.50 netmask 255.255.255.0

# Configure default route gateway and DNS nameservers
net defaultroute 192.168.1.1
net dns 1.1.1.1 8.8.8.8

# Enable or disable managed LAN automation
net lan enable
net lan disable
```

#### Wi-Fi Management via `net`

`net` provides secure profile storage for Wi-Fi credentials (`wifi-store.c`):

```bash
# Add a new Wi-Fi network profile (password stored in protected store)
net wifi add MyHomeNetwork --password SecretPassword --auto yes

# Connect to a known Wi-Fi profile
net wifi connect MyHomeNetwork

# List visible and configured Wi-Fi networks
net wifi list

# Disconnect from current Wi-Fi network
net wifi disconnect

# Modify or delete a profile
net wifi modify MyHomeNetwork --auto no
net wifi delete MyHomeNetwork

# Enable or disable Wi-Fi radio subsystem
net wifi enable
net wifi disable
```

#### Transactional Configuration Console

Running `net` with no arguments enters an interactive console with an
operational mode and a configuration mode (`configure`). In the configuration
mode, changes are staged in a candidate configuration and supporting rollback:
- **`show`**: Inspect the candidate, startup, or running configuration.
- **`commit`**: Atomically validate and apply the candidate to `networkd`, then
  write it to `/etc/net.conf`. `commit confirmed MINUTES` applies the candidate
  with a rollback that `networkd` runs when the time expires; a following plain
  `commit` confirms the change and cancels the rollback.
- **`rollback`**: Revert candidate changes to the active configuration.

---

### 3.2 The `/sbin/ifconfig` Command

[`/sbin/ifconfig`](../../userland/base/ifconfig/main.c) is the low-level BSD
diagnostic tool. It issues direct ioctl system calls (`SIOCGIFFLAGS`, `SIOCSIFADDR`,
`SIOCSIFNETMASK`, `SIOCSIFMTU`) against the kernel network stack without informing
`networkd` or updating configuration files.

```bash
# List all active interfaces
ifconfig -a

# Manually configure IPv4 address and prefix
ifconfig eth0 inet 192.168.1.100/24

# Set interface link state
ifconfig eth0 up
ifconfig eth0 down

# Configure MTU
ifconfig eth0 mtu 1500

# Add/remove IPv6 addresses
ifconfig eth0 inet6 2001:db8::1/64
ifconfig eth0 -inet6 2001:db8::1/64
```

> [!NOTE]
> Changes made via `ifconfig` modify the in-memory kernel interface directly.
> Because `networkd` may reassert managed state on carrier transitions, use
> `/sbin/net` for permanent system configuration.

---

### 3.3 The `/sbin/wifi` Command

[`/sbin/wifi`](../../userland/base/wifi/main.c) communicates directly with kernel
WLAN drivers via 802.11-specific ioctl requests. It is primarily used for hardware
bring-up, testing radio drivers, and troubleshooting signal reception.

```bash
# Bring the wireless radio up or down
wifi wlan0 up
wifi wlan0 down

# Trigger an active background scan
wifi wlan0 search start

# View raw scan results with signal strength and encryption flags
wifi wlan0 list

# View current link status (BSSID, channel, RSSI)
wifi wlan0 status

# Manually connect with raw credentials (bypassing profile storage)
wifi wlan0 connect MySSID MyPassphrase

# Disconnect from current access point
wifi wlan0 disconnect
```

---

## 4. Best Practices for Developers and Users

1. **For General Configuration & Desktop Use**:
   Always use **`/sbin/net`**. It maintains state synchronization with `networkd`,
   preserves credentials securely across reboots, and avoids conflicts with
   automatic DHCP leases.
2. **For Driver Bring-up and Testing**:
   Use **`/sbin/wifi`** to test driver scanning and association independently
   of `networkd`'s automatic state machine.
3. **For Container / Network Namespace Setup**:
   Use **`/sbin/ifconfig`** inside isolated environments where `networkd` is not
   running.
