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
  poll, which the controller's interrupt or the driver's link thread (every
  20 ms) schedules.  `rtl8125.c` interrupts for frames received only, so its
  sent frames wait for the next received one or the link thread.
- `rtl8168.c` (not yet `rtl8125.c`) also interrupts for frames sent (TxOK,
  as Linux's `r8169` unmasks it) and gives the packets of sent frames back to
  the stack through `net_device_tx_done` (`NET_DEVICE_CAP_TX_DONE`): from
  the poll, from a transmit that reclaims, and at close and reset, so that,
  when TCP Small Queues is on (the default; `tcp.tsq=off` turns it off, section 1.3.9), it bounds what a
  connection keeps on its ring.
  A frame waits on that ring only while there is a link: transmit refuses
  frames without one (`ENETDOWN`), and when the link goes down the link
  thread reclaims what the controller finished and, if frames are still on
  the ring, restarts the controller, which gives their packets back, as
  Linux's `e1000e` resets at link down with transmit work left (its
  watchdog's `FLAG_RESTART_NOW`).  Otherwise a connection whose bytes they
  hold would stay throttled even on another interface.  `intel-gbe` does the
  same (section 1.2.1), and `usb-rtl815x` drops its queue of waiting frames
  at link down and takes none without a link, as Linux's `r8152` does
  (`rtl_drop_queued_tx` at carrier off).
- A frame the transmit ring has no room for is refused with `ENOBUFS`.  The
  stack counts it as a queue drop (`tx_dropped`, not `tx_errors`), and TCP
  keeps the refused segment and the ones behind it and sends them again on the
  network worker's next pass (see the comment at the top of
  [`tcp.c`](../../src/kern/net/tcp.c)), so for TCP a refusal costs time, not
  data.  No queue stands in front of the driver, so for a sender that does not
  send again (an ICMP echo reply, UDP, an ARP or neighbour answer, a TCP
  reset) a refusal loses the packet.  TCP marks the packets its output retry
  would send again (`PACKET_BUF_TX_RETRIED`, in `packet-buf.h`), and a driver
  may refuse those a little before its ring is full, so that the last slots
  stay for the other senders; the Wi-Fi data rings do (section 1.2.2), and the
  Ethernet drivers here take every frame alike.
- Both offer `NET_DEVICE_CAP_TX_CSUM_IPV4_TCP`: the controller fills in the
  IPv4 header's and the TCP checksum; for a frame shorter than 60 bytes, which
  the driver pads in a copy, the driver computes them itself.  Received IPv4,
  TCP and UDP checksums the controller found right are marked on the packet.
- TCP segmentation offload (TSO) of IPv4, in `rtl8168.c` (boot parameter
  `rtl8168.tso=on`) and in `intel-gbe.c` for the 82574L only (boot parameter
  `intel-gbe.tso=on`, section 1.2.1); off by default until it has been tried
  on the machine's own controller.  The `rtl8168.c` form is described here.  The driver then offers
  `NET_DEVICE_CAP_SG` and `NET_DEVICE_CAP_TSO4`, up to 64000 bytes and 64
  segments (Linux's values for this descriptor layout), and sends a TSO
  packet as one frame of several descriptors: the headers (in place or in the
  first slot's bounce buffer), then each lent fragment in place.  Every
  descriptor carries the large-send request, the TCP header's offset and the
  segment size; the first descriptor is given to the controller last, and the
  packet, which holds the fragments' references, stays on the last slot until
  the frame is sent.  Descriptors are reclaimed one by one, as the controller
  gives each back.  A packet the descriptors cannot carry is refused with
  `EOPNOTSUPP`, and TCP sends its segments one by one.  `rtl8125.c` has no TSO
  (its 32-byte descriptors have no public source for the large-send bits).

### 1.2.1 Intel Gigabit Ethernet Driver

[`intel-gbe.c`](../../src/drivers/ethernet/intel-gbe.c) (`CONFIG_DRIVER_PCI_INTEL_GBE`,
interfaces `em0`, `em1`, ...) serves two controllers of Intel's e1000 family:
the 82574L (0x10d3, which QEMU emulates as `e1000e`) and the I219-LM (0x15d7)
of a Sunrise Point chipset.  The pure parts (descriptor words, the MDI control
word, the PHY's paged register names, the link-up values) are in
[`intel-gbe-format.h`](../../src/drivers/ethernet/intel-gbe-format.h), which a
host test runs.

- **One file, two kinds.**  Unlike the Realtek pair, the two controllers share
  the hot path: the same 16-byte descriptors, ring registers, interrupt
  registers and tail doorbells.  They differ in how they are reset, how the PHY
  is reached and readied, and in fixed register values, so the PCI device
  number picks a table entry (kind, packet buffer split, PHY address,
  multicast table size) and only those steps branch on it.  Some offsets mean
  different registers on the two kinds (0x10, 0x28, 0xe4); each is written only
  on its own kind.
- **The I219's PHY and the management engine.**  The PHY is outside the PCH and
  shared with the management engine (ME) over SMBus.  Every PHY access holds
  the software flag in the extended configuration register (the 82574 holds
  its MDIO ownership bit, the same bit).  At attach and resume the driver gates
  the hardware's own PHY configuration, takes the PHY out of its ultra low
  power state (through the ME when one is present), brings the MAC-PHY link
  back from SMBus to PCI Express (forcing SMBus, then power-cycling the PHY
  through LANPHYPC unless the ME holds it), and resets the PHY.  A full reset
  resets the PHY with the MAC unless the ME holds the PHY.  Before a reset of
  rings the driver gave the controller, the I219's descriptor rings are flushed
  when PCI configuration word 0xe4 asks for it.  The driver does not load the
  PHY's extended configuration from the NVM; it logs whether the hardware
  leaves that to software.
- **Locking.**  A spinlock guards the rings and the registers the hot path
  writes (interrupt mask and cause, ring tails).  The transition mutex orders
  open, close, restart, suspend and resume and is also held by the link
  thread's look at the link; every PHY access, every write of the device
  control register and every reset run under it, so PHY accesses (which sleep
  while the MDI access completes) never run under the spinlock.
- **Rings.**  Receive uses extended descriptors (as both reference drivers do
  on these controllers) with 2048-byte buffers and the frame check sequence
  stripped; transmit uses a legacy data descriptor, or,
  for a frame whose IPv4 header and TCP checksums the controller fills, a
  context descriptor followed by an extended data descriptor.  Only the last
  descriptor of a frame asks for its status; the driver keeps, for the slot a
  frame starts at, the slot it ends at.  Short frames are padded by the
  controller (from 17 bytes; shorter ones are padded in a copy).
- **Link.**  The link thread reads the MAC's status (link, speed, duplex)
  twice a second and reads the PHY only when that changes, to confirm the link
  and learn the partner's pause, so the PHY the I219 shares with the ME is
  left alone otherwise.  It also adds the MAC's missed-frame count to the
  interface's drops.  When the link comes up the
  driver honours the partner's pause frames if it sends them (it advertises
  both pause bits but never sends pause frames) and, on the I219, sets the
  speed-dependent values (inter-packet gap, the PHY's receive configuration,
  PLL clock gate, K1 clock request, FIFO pointer gap).  Energy Efficient
  Ethernet is not advertised.  LTR, Wake-on-LAN and jumbo frames are not
  implemented.

It shares the stack contract above (poll-driven, `ENOBUFS` on a full ring,
`NET_DEVICE_CAP_TX_CSUM_IPV4_TCP`, received checksums marked,
and, as `rtl8168.c`, `NET_DEVICE_CAP_TX_DONE` with the frames left on the
ring at link down given back by a restart; its sent-frame interrupt is the
transmit descriptor write-back, ICR.TXDW, unmasked as Linux's `e1000e` does
in `IMS_ENABLE_MASK`).

- **TCP segmentation offload (82574L only, boot parameter
  `intel-gbe.tso=on`; off by default, not yet run on a controller).**  A
  controller that is an 82574 (decided by its table entry's kind, not by the
  PCI number) offers `NET_DEVICE_CAP_SG` and `NET_DEVICE_CAP_TSO4`, with
  65536 bytes (Ethernet header included, Linux's default limit for `e1000e`)
  and at most 38 fragments, when the token is on the boot command line.  It
  logs `intel-gbe: em0 TCP segmentation offload on`.  An I219 offers neither
  (the PCH's erratum, as Linux and FreeBSD treat it) and logs that the token
  was not offered.  A TSO packet is sent as one frame of several descriptors:
  a context descriptor (the IPv4 and TCP offsets and checksum places, the
  headers' length, the segment size, and the payload length with the
  segmentation bit), then a data descriptor of a copy of the headers in the
  next slot's bounce buffer plus the first four bytes of the first fragment
  (Linux's `e1000_xmit_frame` pulls those bytes so the first buffer is more
  than the headers), then one data descriptor per fragment (the first one
  without those four bytes); each carries the segmentation and checksum-insert
  bits and only the last asks for its status.  The copy of the headers has the
  IPv4 total length and header checksum zeroed (the controller fills them in
  for each segment); the TCP checksum field is the stack's pseudo-header sum
  without a length.  The packet, which holds the fragments' references, stays
  on the last slot until the frame is sent.  One data descriptor holds no more
  than the controller's transmit packet buffer allows
  (`(PBA >> 16) KB - 96`, at most 24 KB, read once the interface is open); a
  frame that needs more, or that does not fit (a fragment of four bytes or
  fewer first, headers with the pulled bytes over a 2048-byte buffer,
  an offset a context cannot name) is refused with `EOPNOTSUPP`, and TCP sends
  its segments one by one.  The link's speed is not looked at (Linux's
  `e1000e` keeps TSO on at 10 and 100 Mbit/s in practice; FreeBSD's `em(4)`
  masks it there).  The FreeBSD workaround that ends a TSO frame with a
  four-byte descriptor is not taken, as the Linux driver of this controller
  does not have it.  FreeBSD's `em(4)` keeps TSO off by default on every
  controller, and no 82574L has run this code yet.

### 1.2.2 Intel Wi-Fi Driver

[`src/drivers/wifi/intel-wifi/`](../../src/drivers/wifi/intel-wifi/)
(`CONFIG_DRIVER_PCI_INTEL_WIFI`, interfaces `wlan0`, `wlan1`, ...; manual page
`intel-wifi(4)`) is a SoftMAC driver for Intel's PCI Express Wi-Fi adapters.
The common WLAN layer (`src/kern/net/wifi/`) runs the scan, the connection and
the WPA2 handshakes; the driver turns them into firmware commands and passes
802.11 frames both ways.  Two adapters are enabled:

| Adapter | PCI ID | Transport | Boot | Firmware |
| --- | --- | --- | --- | --- |
| Dual Band Wireless-AC 8265 | 8086:24fd, any subsystem | first generation | two images | `iwlwifi-8265-36.ucode` |
| Wi-Fi 6E AX211 | 8086:51f0, one variant | second generation | one image and PNVM | `iwlwifi-so-a0-gf-a0-89.ucode` |

The rows of the 9260 and the 9560 are in the device table but switched off,
as their bring-up is not finished.

- **Layers.**  Each layer knows only the one below it:
  - `intel-wifi-pci.c`: the PCI function, the controller, the firmware epochs
    and the glue to the network device and the WLAN layer.
  - `intel-wifi-devices.[ch]`: the device table.  A row gives the family, the
    transport, the boot flow, the receive format, the NVM method and the
    firmware name; no code compares device numbers.
  - The transport, chosen by the row through the ops of `intel-wifi-trans.h`:
    the second generation (`intel-wifi-trans-gen2.[ch]`, context info,
    MSI-X) or the first (`intel-wifi-trans-gen1*.c`, `intel-wifi-gen1-*`:
    the TFD rings, the single receive queue of the 8000 family, firmware
    sections copied by the service DMA channel, one MSI vector).  The
    transport does not look inside commands.
  - `intel-wifi-firmware.[ch]` and `intel-wifi.c`: the files, accepted only
    by size and SHA-256 from a fixed table, and the TLV parse.
  - `intel-wifi-fwapi.[ch]`: from the image's API words, capabilities and
    command versions, the layout of each command and the station API
    (`MLD` for the AX211, `LEGACY` for the 8265).  Encoders branch on that
    layout, never on version numbers.
  - The commands: `protocol`, `init`, `runtime`, `scan`, `assoc` (the
    connection engine with the MLD steps) and `assoc-legacy` (the older
    steps: PHY and MAC context, binding, time quota, `ADD_STA`, the queue
    configuration, the time event), `key` (`SEC_KEY` or `ADD_STA_KEY`),
    `tx`, `rx`, and for the two-image boot `nvm`, `phydb` and `paging`.
- **Boot flows.**  The AX211 boots one image and reads its NVM through the
  firmware (`intel-wifi-boot.c`, `intel-wifi-runtime-start.c`).  The 8265
  boots two (`intel-wifi-boot-split.c`): the INIT image, whose NVM sections
  are read with `NVM_ACCESS` and whose calibration results are kept (PHY DB);
  then the runtime image, which gets the firmware paging, the PHY DB, the
  Bluetooth coexistence, the auxiliary station, the regulatory country
  (`ZZ`, world) and the scan configuration.  The flow runs at each open of
  the interface and logs how it ended (`two-image boot result=`).
- **Interrupts and locking.**  The interrupt handler only latches and asks
  for a poll; firmware, rings and DMA are touched under the controller's
  lifecycle lock.  The connection's commands are sent one at a time and
  waited for with a deadline; notifications that arrive meanwhile are
  queued.  Commands of a running connection that must not stop the traffic
  (the firmware's rate configuration on the AX211) are put on the command
  ring without waiting and recorded in a table of eight (`intel-wifi-cmdq`);
  their answers are matched by ring slot as they arrive, in the poll or
  during a waited command, and an answer missing after one second resets
  the firmware epoch like a waited command's timeout.
- **Transmit watchdog.**  On the AX211 and the 8265 a frame's deadline from
  the WLAN layer only bounds its acceptance; a ring is reset when its head
  has not been retired for 2.5 s since that ring last advanced (a retired
  frame, or a frame queued on an empty ring), so a deep queue at a low rate
  is not taken for a stuck one.  The 8265's two data queues (4 and 5) are
  watched as one, by a single time of last progress.
- **Transmit rings (AX211).**  Management frames, EAPOL and data that is
  not QoS data go on the ring of TID 15.  A QoS link adds, at the end of the
  association stage, a second ring for the QoS data of TID 0 (allocated with
  the first when the interface opens, its firmware queue removed by the
  association's rollback).  Each ring keeps its own completion flags and
  watchdog time.  The firmware aggregates TID 0 on its own (it runs the
  transmit block-ack session), and a frame sent in an aggregate gets no TX
  response.  The firmware tells how far it got as a 16-bit queue position,
  the position before which it is done with every frame: each block-ack
  notice names one per queue, and each TX response carries one.  The driver
  numbers its frames in the same 16-bit space, from the write pointer of the
  queue setup answer, and retires frames only up to such a position; a
  position that is not past the oldest frame in flight, or that lies beyond
  the newest, retires nothing (a refused position is logged at most once a
  second, `intel-wifi: TX position refused`).  A TX response for a frame the
  position does not cover yet keeps that frame's outcome in its slot
  (`intel-wifi: TX response before its position`, at most once a second),
  and the frame is reported with that outcome when a later position retires
  it; every other frame a position retires is reported as sent.  A ring
  holds at most 255 frames, so the driver never writes a descriptor the
  firmware has not released, and a free descriptor points at a one-buffer
  invalid command instead of being left empty or stale.  The ring of TID 0
  keeps its last 16 slots from frames whose sender sends again after a
  refusal: the WLAN layer passes a packet's `PACKET_BUF_TX_RETRIED` to the
  radio as `WLAN_RADIO_TX_YIELD`, and such a frame is refused (`EBUSY`,
  the ring untouched) once 239 frames are in flight, while any other frame
  may take the ring up to 255.  One TCP connection would otherwise keep the
  ring full and every echo reply or datagram that came between its refusals
  would be lost.  The 8265's data queue 4 keeps the same 16 slots while it
  aggregates (256 slots, 255 frames); before that it holds 31 frames and
  only keeps its four slots for the key handshake.
  Every frame's completion is reported to the WLAN layer exactly once (TX
  response, block-ack notice or watchdog) or left to the end of the
  connection when a queue or the connection goes away, so the AX211
  registers `WLAN_RADIO_CAP_TX_DONE` and its network device has
  `NET_DEVICE_CAP_TX_DONE`.  When a connection ends the driver logs what it
  carried (`intel-wifi: wlan0 tx accepted= completed= dropped=`, the
  block-ack notices, the receive sessions and releases).
- **Transmit rate.**  The firmware API selection (`intel-wifi-fwapi`)
  records who picks the rate: the AX211 image chooses it itself
  (`intel-wifi-ratefw`), the 8265, 9260 and 9560 images leave it to the
  host (a rate table, driven on the 8265 as described below).  After each
  association the AX211 is told what the agreed link allows (amendment,
  streams, MCS sets, coding; `intel-wifi-caps` describes the radio, below) at 20 MHz, and the
  link's full width once the keys are set; without a link, the access
  point's legacy rates of the band (from the Supported Rates elements of
  the scan, without CCK on 5 GHz) at 20 MHz.  Once the firmware accepts the
  configuration the connection's data frames go at the firmware's rate;
  management and EAPOL frames, and data before that answer, keep the basic
  rate.  The firmware's rate changes are logged (`intel-wifi: firmware
  rate`, at most once a second, not for a change of antenna alone).
  On the 8265 the host chooses the rate (`intel-wifi-ratectl`).  After the
  association stage the driver starts a rate control for the connection
  (the agreed link's rates at 20 MHz, or the access point's legacy rates of
  the band without a link) and sends its table of sixteen steps for the
  access point's station without waiting for the answer; the connection's
  data frames keep the basic rate until the firmware accepts the table, and
  then go from the station's table.  The link's full width (up to 80 MHz) is
  added once the keys are active.  Every transmit response of data queue 4
  that names the current table's colour is counted (the rate it started at,
  the retries, the outcome); a response of an older table or of a frame that
  did not go from the table is not.  Each poll advances the rate control,
  which sends a new table (with the next colour) when its best rates change.
  One table awaits its answer at a time: a newer one is held in the command
  table and replaces an older held one, and a table that finds no room is
  sent again by the next poll.  The best rate is logged when it changes
  (`intel-wifi: wlan0 ratectl best=`, at most once a second).  The rate
  control ends with the connection or the firmware epoch.
- **HT and VHT (AX211).**  When the interface opens, the AX211 registers
  WMM, HT on both bands and VHT on 5 GHz (160 MHz, two streams as the NVM
  allows, no beamformee, smallest A-MSDU) with the WLAN layer, and receive
  block-ack sessions with the firmware's reordering when the image lists
  the session command at the layout the driver encodes (`intel-wifi-fwapi`).
  The link the association agrees is narrowed until every
  20 MHz channel it covers allows its width in the regulatory channel
  words (the country answer's under the firmware's regulatory domain, else
  the NVM's) and the regulatory domain allows that width at all, and
  logged (`intel-wifi: wlan0 link mode=`, with the channel that lowered the
  width; the regulatory line gives the country, the domain's capability
  word and how many channels are active, passive, radar or indoor-only);
  the association stage then widens the channel context, sets
  the link's QoS, EDCA and HT protection and the station's MIMO and
  A-MPDU limits, and adds the data queue.
- **HE (AX211).**  The AX211 also registers HE capabilities, a limited
  set (5 GHz at 40, 80 and 160 MHz, two streams, HE-MCS 0 to 11, LDPC,
  STBC, a nominal packet padding of 16 us; no beamformee, no DCM, no
  OFDMA options and no HT-control field; 2.4 GHz at 20 MHz), when the NVM
  allows 802.11ax and the country answer's capability word does not
  forbid it (bit 10 of the layout the driver decodes; a word that does
  not apply forbids nothing).  The registration line ends with `he=1` or
  `he=0`.  Only the unified AX211 image describes HE; the 8265 never
  does.  When the access point's association response agrees an HE link,
  the driver narrows it with the VHT rules (so HE160 needs the radio,
  the access point and the regulatory domain to allow 160 MHz), logs
  `link mode=HE`, and gives the association stage the access point's BSS
  colour and whether the colour is disabled; the station's packet
  extension is always 16 us.  An HT or VHT link carries none of these, so
  its association commands are unchanged.  The firmware's rate lines name
  `he` and its HE-MCS.
- **Receive aggregation (AX211).**  When the access point asks for a
  receive block-ack session (window up to 64), the driver opens it in the
  firmware without waiting (the answer names the firmware's session number,
  which is tied to the TID and reported to the WLAN layer, which then
  accepts the ADDBA request).  Each received frame of the session carries
  the firmware's reorder word, which the driver hands on as the next
  sequence number the firmware expects; the WLAN layer holds and releases
  the frames by it.  The firmware's own timeout and a block-ack request of
  the access point arrive as release notifications, which the driver turns
  into `wlan_station_report_rx_release`.  The association's rollback
  closes every session before the keys and the station go.  A-MSDU inside
  a session is declined.
- **Limits.**  Only WPA2-PSK with CCMP (no SAE; `wifi(4)`).  On the AX211
  data goes at HT, VHT or HE rates with aggregation both ways.  The 8265
  registers its capabilities and connects with HT and VHT links (up to
  80 MHz, narrowed to the regulatory width) and sends its data at the rates
  its host rate control chooses; management frames, EAPOL and data before
  the firmware accepts the first table go at the lowest basic rate of the
  band (1 Mbit/s CCK on 2.4 GHz, 6 Mbit/s OFDM on 5 GHz).  On a QoS link
  the 8265 sends the QoS data of TID 0 on data queue 4, set up as an
  aggregation queue at the end of the association stage, and the driver (its transport), not the WLAN layer,
  numbers that queue's QoS data for the whole connection (the exception
  that `wlan.h` allows a first-generation Intel scheduler); EAPOL,
  management frames and QoS Null go on queue 5.  Receive block-ack
  sessions and transmit completion reports are not offered yet.  The 6 GHz
  band is not used.  On the
  8265 a scan can miss a 2.4 GHz network that other systems see: the
  firmware does not pass its beacons up, and the cause is not known.
- **High-throughput paths of the WLAN layer.**  The common WLAN layer can
  agree HT, VHT and HE links, send QoS data, run block-ack sessions and
  reorder aggregates, but only for a SoftMAC driver that opts in: the
  driver describes its radio with `wlan_station_capabilities_set()` while
  the station is down (`include/kern/net/wlan-link.h`) and provides the
  matching optional methods of `struct wlan_radio_ops`.  The station then
  adds the HT, VHT, HE Capabilities and WMM Information elements to its
  association request, agrees the link from the association response
  (`wlan-ht`) and hands it to the driver before `association_set`, numbers
  the QoS data of each TID itself, keeps one replay counter per TID, runs
  the ADDBA and DELBA exchanges (`wlan-ba`) with the driver's requests and
  reports in between, reorders what arrives inside a session with its own
  timer or the firmware's next sequence number (`wlan-reorder`; the replay
  check is made when a frame is released), and with
  `WLAN_RADIO_CAP_TX_DONE` holds each data packet until the driver reports
  it sent.  That state belongs to one connection generation and is
  discarded when it ends.  A driver that registers nothing sends exactly
  the frames it sent before; only the receive path (QoS data of TIDs 0-7,
  the replay counter per TID) is shared by every SoftMAC driver.  The one
  exception to the WLAN layer owning every protocol value is a driver whose
  firmware aggregates on a queue tied to the sequence number (the first
  generation Intel scheduler): it overwrites that TID's sequence numbers.
  `intel-wifi` registers capabilities on the AX211 (above); the other
  drivers register none.
- **Beacon watch.**  A SoftMAC station ends the connection (`ETIMEDOUT`,
  and the log line `no beacon of the access point for N ms; leaving`) when
  no beacon of the joined BSS arrived for twenty beacon intervals (at least
  two seconds).  A radio whose firmware watches the beacons itself and
  reports their loss as a link loss registers `WLAN_RADIO_CAP_BEACON_FILTER`
  (`mt792x` on connac2, after it sent the BSS information's beacon-filter
  tag at the association): the common layer then never ends a connection on
  silence, but a beacon that does arrive still moves the deadline that the
  channel-switch and operation checks use.
- **Channel switches.**  The WLAN layer does not follow an access point to
  another channel or width.  When a beacon of the joined BSS, or a channel
  switch action frame from it, announces a switch to another channel (the
  Channel Switch Announcement or Extended Channel Switch Announcement
  element), the station ends the connection on its worker's next pass
  (`wlan: wlan0: channel switch to N announced ...; leaving`), so it stops
  sending on the channel the access point leaves, and networkd joins again
  after a scan; until the switch is due, scans do not offer that BSS on its
  old channel.  A switch to the same channel is ignored unless a beacon
  asks the stations to stop sending.  The same
  happens when the access point narrows its channel below the agreed link
  (its HT or VHT Operation element, a Notify Channel Width or an Operating
  Mode Notification frame).  A FullMAC radio's firmware handles these
  itself.
- **Scan trace.**  `INTEL_WIFI_SCAN_TRACE` in `intel-wifi-pci.c` and
  `WLAN_SCAN_TRACE` in `src/kern/net/wifi/wlan.c` are compile-time switches,
  off in the product build.  On, the driver logs each scan's 2.4 GHz dwell and
  frame counts and the first beacon of each BSSID with its PHY rate word,
  and the WLAN layer logs each scan's summary and the records it dropped.
  Frames the parser or the decoder refused are logged either way.
- **Bz and Sc generations (not implemented).**  The headers already carry
  the newer adapters (Bz, Gl, Sc and the Ma variant of the AX211 family);
  the functions behind them are stubs that refuse, so no new adapter is
  enabled yet.  The design:
  - Two-stage selection.  A PCI row gives the generation and the platform
    (transport, register set, receive descriptor size, the subsystems it
    takes).  A row that chooses a variant reads the MAC and radio identity
    from the device's registers after power-up, and a board variant table
    picks the firmware image, its API or core number, and the PNVM source.
    A board with no variant is not published as a network device: the
    driver logs its identity and the firmware name it would need.
  - Register sets and command profiles.  The MMIO layer and the transport
    choose their register sequences by the row's register set (AX210, Bz,
    or the first generation), not by device numbers.  The image's API words
    pick one of three command profiles (API 89 as the AX211 uses today,
    API 100, and core 107); encoders and decoders branch on the layout the
    profile names, and a command a profile does not send is marked as not
    sent rather than skipped by version checks.
  - PNVM.  The AX210 family with a GF radio keeps its separate `.pnvm`
    file; the Bz and Sc families take the platform data from the payload
    record inside the firmware file.
  - Bands.  Only the 2.4 and 5 GHz bands with HE (Wi-Fi 6) are planned:
    frames the firmware reports on 6 GHz are dropped, and Wi-Fi 7 (EHT) is
    not registered, so the fields of EHT in the commands stay zero.

### 1.2.3 MediaTek MT792x Wi-Fi Driver

[`src/drivers/wifi/mt792x/`](../../src/drivers/wifi/mt792x/)
(`CONFIG_DRIVER_PCI_MT792X`, interfaces `wlan0`, `wlan1`, ...; manual page
`mt792x(4)`) is a SoftMAC driver for the PCI Express Wi-Fi 6 and 6E adapters
of MediaTek's MT792x family (the Wi-Fi 7 chips of the family are planned, see
the table).  The common WLAN layer (`src/kern/net/wifi/`) runs the scan,
the connection and the WPA2 handshakes; the driver turns them into firmware
commands and passes 802.11 frames both ways.  The firmware of these chips has
no supplicant of its own (Linux's `mt7921` and `mt7925` are SoftMAC drivers
too), so nothing of the connection is offloaded except what the list below
names.  The driver is off by default (`CONFIG_DRIVER_PCI_MT792X ?= n`, and no
platform turns it on) and no adapter has run this code yet: everything below
is checked by host tests of the pure modules and by builds, not on hardware.

| Chip | PCI IDs | Generation | State | RAM firmware (`/lib/firmware/mediatek/`) |
| --- | --- | --- | --- | --- |
| MT7921 | 14c3:7961, 14c3:0608 | connac2 | enabled | `WIFI_RAM_CODE_MT7961_1.bin` |
| MT7920 | 14c3:7920, or 14c3:7961 whose bound-option bit says MT7920 | connac2 | enabled | `WIFI_RAM_CODE_MT7961_1a.bin` |
| MT7922 | 14c3:7922, 0b48:7922, 14c3:0616 | connac2 | enabled | `WIFI_RAM_CODE_MT7922_1.bin` |
| MT7925 | 14c3:7925, 14c3:0717 | connac3 | row present, not enabled | `mt7925/WIFI_RAM_CODE_MT7925_1_1.bin` |
| MT7927 | 14c3:7927, 14c3:6639, 14c3:0738 | connac3 | row present, not enabled, firmware not pinned | `mt7927/WIFI_RAM_CODE_MT6639_2_1.bin` |

Each chip also loads a ROM patch file of the same family.  "Enabled" means
attach goes on; for a row that is present but not enabled attach logs
`mt792x: pci ... family NAME not enabled` and leaves the adapter alone.  A
chip number the table does not list is refused with `chip 0x.... not
supported`.  The MT7925 and MT7927 rows exist so that their differences from
connac2 sit in the device table from the start, but their firmware start, their
commands and their descriptors are not written yet: planned.

- **Layers.**  Each layer knows only the one below it, and the files that do
  not touch hardware are pure modules with host tests:
  - `mt792x-pci.c`: the PCI function, the controller (lifecycle states
    `ATTACHED`, `PUBLISHED`, `STARTING`, `RUNNING`, `STOPPING`, `RECOVERING`,
    `STOPPED_FOR_RESTART`, `QUARANTINED`), power ownership, the chip reset,
    the interrupt, the poll, and the network device and the WLAN station.
  - `mt792x-radio.c`: the `struct wlan_radio_ops` of the WLAN layer (scan,
    connection, keys, block ack, close) as MCU commands.
    `mt792x-txrx.c`: the send path, the receive service and the transmit
    watchdog.  `mt792x-recover.c`: the fatal latch and the stop order.
  - `mt792x-fwload.c`: the firmware start.  `mt792x-fwimage.c`: reads a file
    and accepts it by size and SHA-256.  `mt792x-mcuq.c`: the MCU transport.
    `mt792x-dma.c`: ring memory and the DMA engine.  `mt792x-mmio.c`:
    register access.
  - `mt792x-devices.[ch]`: the device table.  A row gives the family, the
    generation, the firmware files with their sizes and digests, the ring
    layout, the interrupt bits, the register remap rules and the reset
    method; no code compares device numbers.
  - Pure modules: `remap` (logical register address to BAR offset), `fwfile`
    (patch and RAM image layout, the CLC tables), `ring` and `token` (ring
    books and transmit tokens), `report` (the report queue below), `mcu` (the
    command and event codec), `cmdfw`, `cmdbss` and `cmdscan` (command
    payloads and answers), `txd` and `rxd` (transmit and receive
    descriptors), `frame` (802.11 header length, CCMP header), `regd`
    (regulatory tables) and `caps` (capabilities).  The command builders and
    descriptor formats branch on the generation passed in; connac3 branches
    are not implemented (ENOTSUP).  The values in them come from the public
    behaviour of the Linux `mt76` driver and are cited block by block.
- **Firmware.**  The files are read from `/lib/firmware/mediatek/` (the
  package `mt792x-firmware`, which fetches them from one fixed
  linux-firmware commit, checks size and SHA-256 and installs
  `LICENCE.mediatek` with them) and are accepted only when their size and
  SHA-256 are those the device table pins.  Anything else is refused with a
  log line and the open fails.  The MT7927 row pins no file, so it cannot
  load one.  The start (`mt792x-fwload.c`), at each open and at each restart
  after a fatal error, logs `firmware stage=<name> result=<errno> ms=<n>` for
  each of eight stages: `power` (driver ownership, the subsystem reset, the
  rings and the DMA engine, the power-on command), `patch` (a lock on the
  ROM patch; when the chip already holds it the stage is skipped, otherwise
  the sections are downloaded in 4096-byte pieces and the patch is
  finished), `ram` (the RAM sections, then the start command), `ready`
  (the N9 processor reports ready within 1500 ms), `caps` (the NIC
  capability answer: the MAC address, bands, streams; and the efuse
  hardware type), `clc` (the country-limit tables of the RAM image that
  match the hardware type, with the world rules only), `mac` (the MAC and
  band initialisation, the RTS threshold) and `radio` (MAC enable, the
  channel domain, the transmit power limits, the receive path, the LED).  A
  failed start is tried once more; a second failure leaves the chip reset
  and in firmware ownership.  The MAC address comes from the firmware, so
  when the adapters are published at boot (after the root file system is
  up) the driver starts the firmware once, reads the address, stops it, and
  only then creates `wlan0`; an adapter whose firmware cannot be started or
  gives no usable address is not published.
- **Interrupts and locking.**  The adapter uses one message-signalled
  interrupt, or a legacy line when none is available (log `interrupt msi`
  or `interrupt intx`).  The handler masks the chip's host interrupts,
  latches that one arrived and asks for the poll (`net_device_schedule_poll`);
  on a shared line it answers only when the status register shows a cause or
  an earlier interrupt is still latched.  Everything else happens in the
  poll, under the controller's lifecycle lock (a mutex): acknowledge the
  interrupt, service the receive rings (MCU events, transmit-free notices,
  frames), hand unsolicited events to the radio, expire the MCU tables,
  run the watchdogs, run a pending recovery, then drop the lock, deliver the
  queued reports, and unmask the interrupt.  The kernel has no timer for
  drivers, so the poll schedules itself again while tokens, asynchronous
  commands, parked sequence numbers or reports are outstanding; the watchdogs
  run on those polls.  Two spinlocks sit beside the lifecycle lock: the
  interrupt latch, which the handler takes alone, and the register window
  lock inside `mt792x-mmio.c`, which guards the remap window that most chip
  registers are read through and is taken after the lifecycle lock.
- **MCU commands.**  Commands go through a ring of the DMA engine and are
  sent one at a time when the caller needs the answer, with the caller's
  deadline and a firmware limit of 3 s; while it waits the driver services
  the receive rings, so answers, events and transmit-free notices keep being
  consumed.  A command whose caller gave up is kept as an orphan and its late
  answer is dropped.  Commands that must not block the caller (block-ack
  setup, the remain-on-channel request, scan start, channel domain, transmit
  power) go on without waiting and are recorded in a table of eight, their
  answers matched by sequence number in the poll or during a waited command.
  The firmware numbers commands with four bits (1 to 15), so a number is
  not reused while an answer for it may still arrive: the numbers of commands
  that get no answer, and of expired ones, stay parked for 3 s or until an
  answer arrives.  If all fifteen are held, the send fails with ENOBUFS.
  The firmware limit expiring is fatal, except for the remain-on-channel
  request, whose answer may never come: that case is counted and logged at
  most once a second.
- **Reports to the WLAN layer.**  Reports that only latch (scan channel
  ready and complete, scan error, block-ack state) are made from anywhere.
  Reports that take the WLAN station's control gate (a received frame, a
  scanned frame, a transmit completion, a link loss) are only queued by the
  driver code that finds them, in a queue of 576 entries with 32 slots of
  4112 bytes for frames, and are delivered by the poll after it has dropped
  the driver's locks.  A radio operation is called with that gate held, so
  it never delivers.  A frame is copied from the receive buffer into a slot
  first, so the receive ring can be rebuilt while it waits.  A slot is not
  reused before its frame is delivered.
- **Scan.**  The firmware scans one channel per request (a hardware scan
  with a dwell time of its own, `WLAN_SCAN_CHANNEL_OFFLOADED_DWELL`) and
  sends the probe requests of an active scan itself.  Only the channels the
  world rule set lets the driver probe (2.4 GHz 1 to 11) are scanned
  actively.  The request names the channel and
  whether it is scanned actively; the radio reports the channel ready when
  the command is on the ring and complete when the firmware's scan-done
  event arrives.  The scan-done event's number is compared with the number
  of the scan, but a mismatch is accepted when one scan is outstanding
  (logged once).  Beacons and probe responses come up the data ring as
  frames and are reported as scanned frames.
- **Connection.**  `connect_start` creates the station record of the access
  point and the BSS record, and asks the firmware to stay on the channel for
  the join (remain-on-channel, at most 1000 ms, asked once); a firmware
  without the channel-manager feature gets a plain channel switch instead.  The
  authentication and association frames go out as management frames at the
  lowest basic rate of the band.  `association_set` returns the channel, then
  sends the BSS record with the agreed width, the access point's station
  record with its HT, VHT and HE parameters, the station record of the group
  address, and, on a QoS link, the EDCA parameters.  Leaving removes the
  records in the reverse order; when the firmware is already stopped the
  driver only forgets them.
- **Keys and CCMP.**  The hardware encrypts and decrypts (CCMP only).  A
  pairwise or group key is written into the station record of the access
  point or of the group address.  A key that replaces one already installed
  is only kept by the driver until `keys_activate`, because the last frame
  of the old handshake still has to go out under the old key.  A frame to
  send is handed over with its CCMP header removed and the protect bit set;
  the hardware inserts its own header and packet number, so the packet
  number the WLAN layer counts is not on the air (an exception to the WLAN
  layer's rule that the protocol values of a frame come from the common
  layer).  On receive, the hardware has decrypted and removed the CCMP header
  and the MIC; the driver rebuilds the header from the packet number and key
  index the hardware reports, appends eight bytes where the MIC was, and
  marks the frame decrypted, so the WLAN layer's replay check and the rest of
  its receive path work unchanged.
- **Transmit path.**  A transmit slot is a token: the number is a slot in
  the low 9 bits and a 6-bit generation above it (a generation runs 1 to 62),
  and there are 256 slots of 2560 bytes.  The frame is copied to offset 64
  of its slot's buffer behind a transmit descriptor (32 bytes) and a
  descriptor of buffer addresses (32 bytes), and the ring descriptor points
  at that start, so the buffer stays valid for as long as the token does.
  Management frames go on the management queue and the handshake frames on
  the queue of their TID's access category, both at the lowest basic rate of
  the band (1 Mbit/s on 2.4 GHz, 6 Mbit/s on 5 GHz); data frames go at the
  firmware's own rate.  The rings are small: the data transmit ring has 256
  descriptors, the MCU ring 64 and the firmware download ring 32.  The frame's
  802.11 sequence number is set by the WLAN layer and given to the hardware
  to use.  Admission is bounded by both the ring's free space and the free
  tokens; when one runs out, the call waits a short time, running the
  receive service, and then fails with ENOBUFS.
- **Transmit reclaim.**  A frame's memory is returned in two steps that
  rely on different hardware signals.  The ring descriptors are returned
  only up to the DMA index the hardware reports, and only when that index
  lies between the oldest descriptor not returned yet and the newest one
  put on the ring; any other value reclaims nothing (it is logged at most
  once a second, and two in a row are fatal).  The frame's token and
  buffer are returned only when the hardware names the token in a
  transmit-free notice: the notice's identifier must name a slot in use whose
  generation matches, and it returns the token exactly once.  An identifier
  out of range, of a free slot or of another generation returns nothing and
  is counted; the free slots are reused first-in first-out, so a late or
  duplicated notice can name a rented-out slot again only after it has been
  rented out sixty-two times.  Every frame the WLAN layer waits for (the
  frames that carry a completion cookie: handshake frames and data) is
  reported complete from its notice, so the driver registers
  `WLAN_RADIO_CAP_TX_DONE`; management frames carry no cookie and are not
  reported.  Whether the notice's status of zero means that the access point
  acknowledged the frame is not confirmed on hardware.
- **Receive path.**  A connac2 chip has two event rings (8 and 128
  descriptors) and a data ring (256 descriptors), all armed from the
  start; the driver classifies every packet by its descriptor (frame, MCU
  event, transmit-free notice, transmit status), not by the ring it came
  from.  A frame goes up when the descriptor shows no FCS error, no length
  error, nothing the chip translated to Ethernet, no A-MSDU part and no
  fragment, and, when encrypted, CCMP that the chip decrypted with a packet
  number (the driver switches the hardware's translation and
  de-aggregation off).  Anything else is dropped and counted.  When the
  report queue has no free frame slot, the data ring is left unread for the
  next poll, while a frame on an event ring is dropped so that an answer
  behind it is not held up.
- **Transmit watchdog.**  A fatal error is latched when the data ring holds
  descriptors but has not advanced for 2.5 s, or when a token has been out
  for 5 s.  A block-ack setup that waits for its TID to drain has a deadline of its
  own (the WLAN layer's, else 1 s); missing it fails that setup and is not
  fatal.
- **Regulatory.**  The firmware has no country logic, so the driver tells
  it which channels it may use.  There is no country setting yet; the driver
  uses the world rule set only (alpha2 `00`, taken from the reference
  world regulatory domain of Linux, `net/wireless/reg.c`): 2.4 GHz channels 1 to 11 may be probed,
  12 and 13 only listened on, 14 is off; every 5 GHz channel (36 to 64, 100
  to 144, 149 to 165) is listen-only; channels 169 to 177 are off; every
  listed channel is held to 20 dBm.  Channels 52 to 64 and 100 to 144 need
  radar detection (DFS).  They are enabled in the scan profile, the channel
  domain and the width rule, but stay listen-only: they are scanned
  passively and joined only when the access point was heard in a scan, and
  the WLAN layer ends a connection when the access point announces a channel
  switch (the channel-switch item of the Intel Wi-Fi driver above; it is a
  rule of the WLAN layer for every SoftMAC driver).  The driver detects no
  radar itself, which is the access point's job.  The same table
  produces the scan profile, the channel domain given to the firmware, the
  transmit power limits and the link width, so they cannot disagree.  The
  width an association may use is narrowed until every 20 MHz channel the
  link covers is allowed at that width, and the radio's own width limit
  applies on top.  The firmware's country-limit tables are used with the
  world rules only.  The 6 GHz band is not used.  Whether the firmware
  starts to authenticate and transfer data on a channel marked listen-only
  is not confirmed; if it does not, the join of 5 GHz access points needs a
  different channel domain (not written).
- **HT, VHT and HE.**  At each open the driver registers WMM, HT on both
  bands, VHT on 5 GHz and HE on both bands with the WLAN layer from the
  firmware's NIC capability answer (HE only when the firmware reports it):
  up to two streams, LDPC, one-stream receive STBC, the smallest A-MSDU, no
  beamforming, a receive block-ack window of 64, HE-MCS 0 to 11, HE at
  20 MHz on 2.4 GHz and up to the radio's width on 5 GHz, and no TWT.  The width is limited to 80 MHz: the firmware's
  answer does not say reliably whether 160 MHz is available, so the driver
  does not report it, even for the MT7922.  After an association the agreed
  link (mode, width, the access point's HE capability bytes) is handed to
  the firmware in its station record; the firmware picks the rate.  The
  transmit side of a block-ack session is prepared by letting the TID's
  frames drain (new frames of that TID are refused meanwhile), then telling
  the firmware to start the session from the next sequence number; the
  receive side opens a session of the requested window.  Both go as the pair
  of commands that connac2 needs.  Received frames are reordered by the WLAN
  layer's own timer, not by the firmware.  The association logs
  `link ... mode=<legacy|ht|vht|he> agreed_width=<n>`.
- **Recovery.**  A fatal error is latched from a core-dump event, a firmware
  limit expiring on a command, a stalled transmit watchdog, two bad DMA
  indexes in a row, or a DMA engine that does not stop.  The first cause is
  kept, further commands fail at once (`EIO`) and the poll is scheduled
  although no interrupt may come.  The poll then follows one order: the
  host interrupts and the DMA engine are stopped and the wireless subsystem
  is reset (when the reset cannot be confirmed the adapter is quarantined and
  a stop is retried every second); the host's state (connection, keys,
  tokens, rings, parked sequence numbers) is forgotten without sending any
  command; a link loss is queued with the error `EIO` and delivered by the
  next flush; then a restart is requested, which runs from the WLAN layer's
  retirement thread, starts the firmware again and puts the station back to
  idle.  The connection itself comes back through `networkd`.  After three
  restarts in a row that fail the interface is left down (`recovery left the
  interface down after 3 restarts`); a completed scan or a user's open
  resets the count.  A kernel built with `CONFIG_MT792X_TEST_FATAL=y` asks
  the firmware to assert 30 s after the keys are in, up to five times; this
  switch is off in every product build.
- **Limits.**  Only WPA2-PSK with CCMP (no SAE; `wifi(4)`).  Station mode
  only, on 2.4 and 5 GHz; the 6 GHz band, Wi-Fi 7 (EHT), multi-link and
  320 MHz are not used even by the connac3 chips.  The width stops at
  80 MHz.  The WLAN layer has no country setting, so the world rule set is
  fixed.  There is no power saving: the chip stays in driver ownership while
  the interface is open and goes back to firmware ownership when it is
  closed.  A system sleep is refused while the interface is open.  Received
  A-MSDU frames are not accepted, as the WLAN layer cannot take them (the
  hardware's splitting is switched off).  Not
  written yet: the connac3 chips (MT7925 and MT7927: a bus with a second
  remap level, unified command formats, new descriptor layouts, a different
  reset for the MT7927), which are planned to run as single-link HE
  stations like the connac2 chips.  Not confirmed on hardware, because no
  adapter has run the driver: the firmware start order, every command
  payload, the scan-done number and probe contents, what the transmit-free
  status means, the hardware's use of the given sequence number, the rate
  adaptation, aggregation, the recovery and the join of listen-only
  channels.

### 1.3 TCP

TCP is [`tcp.c`](../../src/kern/net/tcp.c) with the CUBIC arithmetic in
[`tcp-cubic.c`](../../src/kern/net/tcp-cubic.c); a connection's state is
`struct tcp_socket` in
[`tcp-socket.h`](../../include/kern/net/tcp-socket.h).  This section states
how the implementation is organised and why each part is built the way it is
(1.3.1), what is not built (1.3.2), and each part in turn (1.3.3 to 1.3.9).
What a program or an administrator sees (the socket options, `TCP_INFO`, the
system variables, `net.tcpstats`, the offloads and the limits) is in
[`tcp.md`](../specs/tcp.md) and [`sysctl.md`](../specs/sysctl.md).

#### 1.3.1 How it works

- **Send ring.**  Every segment sent is a copy in a ring of `struct
  tcp_pending` entries, oldest first (`send_capacity` entries).  On the
  64-bit machines the ring starts at `TCP_SEND_QUEUE_START` (768) and grows,
  doubling, up to `TCP_SEND_QUEUE_MAX` (4096) as the send buffer does
  (1.3.7); the 32-bit boards keep 8.  An entry is *sent* (handed to the
  device), *unsent* (refused by the device or the packet pool, or rewound by
  a timeout, or held back by pacing or TCP small queues), and carries its
  SACK mark (`sacked`), its loss mark (`lost`) and whether it was resent in
  the current recovery (`resent`).  An acknowledgement retires the entries it
  covers.  A new entry starts with every mark clear: its slot may have held a
  segment that was resent, lost or SACKed.  A segment is queued only when the
  windows have room for it: the peer's window over everything after `SND.UNA`,
  and the congestion window by the measure the sending is held to, which is
  what was queued after `SND.UNA`, or, while PRR reduces the window (a fast
  recovery with SACK, a cut for ECN marks), what is in the network
  (`prr_pipe`) and the entries queued but not sent.  While a recovery with
  SACK has holes to resend, no new data is queued or sent (RFC 6675's NextSeg
  resends lost segments before new data; 1.3.4).  A writer waiting for room
  is woken at a low-water mark (half the ring, half the send buffer and a
  quarter of the window free), or, while PRR runs, as soon as what it asks
  next would be taken (a full segment, or what a short last entry still
  takes); it is checked again after a recovery has resent the holes.
- **One worker, deadlines.**  All timers run in the network worker
  ([`core.c`](../../src/kern/net/core.c)): each pass runs `tcp_timer_run()`,
  polls the devices, takes input, and flushes the delayed acknowledgements;
  the worker then sleeps until the earliest deadline that
  `tcp_timer_next_deadline()` reports.  A connection's deadlines are the
  retransmission timeout (`retransmit_deadline`), the loss timer (the tail
  loss probe or RACK's reordering timer, `loss_deadline`), the output retry
  of refused, paced or held segments, keepalive, and the closing states'
  waits.  The scheduler's clock, `sched_ticks()`, is in milliseconds; TCP's
  own clock, `tcp_now_us()`, is in microseconds.  An acknowledgement that
  makes an immediate resend or a send due asks for one more pass
  (`tcp_timer_pass_request()`), which the worker takes as work before it
  sleeps, so the resend does not wait for the next tick; the cost is one more
  pass over the connections for each batch of input that asks.
- **No checksum on the loopback.**  `lo0` says it computes the IPv4 and TCP
  checksums (`NET_DEVICE_CAP_TX_CSUM_IPV4_TCP`), so TCP leaves them out, and
  `loopback_transmit()` hands the segment back marked as checked: it never
  left this host's memory.  A packet socket on `lo0` therefore sees the
  partial sum in the checksum's field, as it does for a frame sent through an
  Ethernet device that computes them.  TCP over IPv6 and UDP still carry and
  check theirs.
- **IPv6's timers keep the time they are next due.**  A busy worker passes
  thousands of times a second, and most passes have no IPv6 work.
  `ipv6_timer_run()` looks at the devices, the interfaces' records and the
  routes only when `ipv6_due_ms` has come, which is never more than a second
  ahead (the look at the carrier), and `nd6_timer_run()` walks the neighbor
  cache only when `nd6_due_ms` has come.  Each may be early, never late, so
  **whatever sets a time must bring it forward**, under the same lock: an
  address or a route added, a redirect taken and IPv6 turned on set
  `ipv6_due_ms` to 0; each change of a neighbor's entry calls
  `nd6_due_lower_locked()`; and a device created or a carrier changed is told
  with `ipv6_devices_changed()`.  A record without carrier has no due time,
  since nothing of it moves on until the carrier is back.
  `tests/ipv6-timer-host-test.sh` checks the times with a worker that passes
  every millisecond and with one that sleeps until the deadline.
- **Round trip.**  Every acknowledgement that retires or newly SACKs an
  entry never resent gives a sample in microseconds (1.3.3), and with
  timestamps an echo gives one where Karn's rule leaves none (1.3.7).  The
  timeout is RFC 6298's with a 200 ms floor on the variation term, Karn's
  rule and exponential backoff.
- **Loss recovery.**  A loss is found, with SACK and RACK on, by RACK
  (RFC 8985); with SACK and RACK off, by RFC 6675's IsLost and three
  duplicate acknowledgements; without SACK, by three duplicate
  acknowledgements (NewReno); and for a tail by the probe timeout (1.3.4).
  Recovery spreads the window's
  reduction (PRR) and undoes it when the resends were needless (D-SACK,
  Eifel, F-RTO; 1.3.5).  A timeout is checked for being spurious (F-RTO) and
  otherwise rewinds every segment after the oldest (go-back-N) and restarts
  in slow start.  The recovery a timeout starts clears every loss mark, so a
  segment found lost after it is a go-back-N resend lost again: the holes,
  the oldest among them, are resent as in a fast recovery (1.3.4).
- **Congestion control.**  Reno, CUBIC (RFC 9438, the default) and BBR
  (version 3, 1.3.9), chosen per socket (`TCP_CONGESTION`) or by default
  (`net.tcp.congestion`).  For Reno and CUBIC, slow start grows by at most
  two segments an acknowledgement (RFC 3465), ends early on a growing round
  trip (HyStart++), a window that the sending does not fill does not grow
  (RFC 7661), an idle connection restarts from the initial window, and
  pacing is available (1.3.6).  ECN and Accurate ECN follow `net.tcp.ecn`
  (1.3.9).
- **Windows and buffers.**  Window scaling (this end's shift is 7 on the
  64-bit machines, 5 on the 32-bit boards), receive and send buffer
  auto-tuning on the 64-bit machines (1.3.7), receiver silly window
  avoidance, the persist timer, Nagle and `TCP_NODELAY`.
- **Path and handshake.**  IPv4 path MTU discovery with a black hole
  fallback, `TCP_MAXSEG` (1.3.8); a listen backlog of 128, SYN cookies and
  TCP Fast Open (1.3.9).
- **Output.**  Every segment of a connection goes to the device under the
  connection's output lock, so the device takes them in the order their
  headers were written.  TCP segmentation offload, GRO and TCP small queues
  are built; TSO and GRO are off by default and a boot token turns each on, and
  TCP small queues are on by default (1.3.9).
- **Input.**  The next data in order, on an established connection with
  nothing of its own to send or out, no loss recovery and no ECN, takes a
  short path (`tcp_input_fast`) in one hold of the socket lock, a packet GRO
  merged as a whole.  Every other segment, and any whose options are more
  than the timestamps, goes through all the steps of `tcp_segment_input`;
  both leave the connection in the same state.
- **Counters and switches.**  `net.tcpstats` (`struct tcp_stats_entry`,
  [`<uapi/sysctl.h>`](../../include/uapi/sysctl.h), version 4) gives each
  socket's state and counts; `TCP_INFO` gives a connection's own (1.3.8);
  each feature that changes behaviour has a switch under `net.tcp`
  (1.3.3).

#### 1.3.2 What is not built, and the order the parts were added in

Not built:

- TSO of IPv6 (`TSO6`), which would also need an IPv6 transmit checksum
  capability that no driver offers; TCP makes TSO packets for IPv4 only.
- TSO on the RTL8125 family (its 32-byte descriptors have no public source
  for the large-send bits) and on an I219 (its chipset's erratum).
- LRO (hardware receive offload), which the Realtek controllers do not have
  and which merges what the GRO rules refuse; software GSO, which saves
  nothing here (1.3.9).
- BBR as the default congestion control (it is selectable; CUBIC stays the
  default until BBR has passed the checks on real machines).
- Packetization-layer path MTU discovery (RFC 4821) and any upward probing
  after the black hole fallback; the slow decay of a window the application
  leaves unused (RFC 2861); `TCP_CORK` and `TCP_NOPUSH`.
- A congestion control per route (a socket's choice or `net.tcp.congestion`
  is all there is).

The parts were added in an order that put first what can stop a flow for a
timeout (the 0.2 to 1 s pauses seen on 2.5 and 10 Gbit/s links), then what
makes recovery and slow start less abrupt, then what improves the speed and
the reach of the path.  Each step builds and is checked on its own.

| Step | Adds | Needs |
| --- | --- | --- |
| 1. Foundation | microsecond send times per segment, a round-trip sample per acknowledgement, the loss deadline shared by the probe timers, the test loss hook, the new counters | none |
| 2. Loss detection | per-segment `lost` marks; RFC 6675 IsLost; Limited Transmit (RFC 3042); RACK (RFC 8985 section 6) with the tail loss probe moved onto it | 1 |
| 3. Recovery and undo | PRR (RFC 6937); D-SACK undo of needless resends (RFC 3708); F-RTO (RFC 5682, SACK variant) | 2 |
| 4. Slow start and sending | HyStart++ (RFC 9406) for Reno and CUBIC; the restart window after idle (RFC 5681 section 4.1); pacing | 1 (HyStart++ needs per-acknowledgement samples) |
| 5. Timestamps and buffers | RFC 7323 timestamps (RTTM, PAWS) and Eifel detection (RFC 3522) for the undo; send buffer auto-tuning; a ring that grows | 1, 3 |
| 6. Path and options | IPv4 path MTU discovery (RFC 1191, RFC 5927 checks) with black hole fallback; `TCP_MAXSEG`; `TCP_INFO` | none |
| 7. Congestion signals | ECN (RFC 3168) and AccECN (RFC 9768); BBR as a third congestion control (1.3.9) | 3, 4 |
| 8. Handshake | listen backlog 128; SYN cookies (RFC 4987); TCP Fast Open (RFC 7413) | 5, 7 |
| 9. Offloads | serialized output per connection; driver TSO, GRO and TCP Small Queues (TSO and GRO off by default, TSQ on by default) | 4, 5, 7 |

#### 1.3.3 Foundation

- **Time base.**  A TCP clock in microseconds, `tcp_now_us()`, from
  `kern_clock_gettime(CLOCK_MONOTONIC)` (the counter's resolution, not the
  millisecond tick).  Each `struct tcp_pending` gains `sent_us` (32 bits,
  compared modulo 2^32: a segment is never outstanding for 71 minutes,
  given up after R2), written each time the entry is handed to the device,
  first send or resend.
- **Round trip per acknowledgement.**  An acknowledgement that retires or
  newly SACKs an entry never resent gives a sample: now less that entry's
  `sent_us` (the newest such entry, as Linux's `tcp_ack_update_rtt` and RACK
  take it).  It feeds RFC 6298's estimator in microseconds; the single timed
  segment (`rtt_timing`) goes.  Karn's rule holds because resent entries give
  no sample.  The 200 ms floor of the timeout stays.  This gives a LAN its
  real round trip, which the probe timeout, RACK's reordering window and
  HyStart++ need.
- **One loss timer.**  `tlp_deadline` becomes `loss_deadline` with a kind
  (`TCP_LOSS_TIMER_TLP` or `TCP_LOSS_TIMER_RACK`), as RFC 8985 arms one of
  the reordering timer, the probe timeout and the retransmission timeout at
  a time.  The retransmission timeout stays in `retransmit_deadline`; the
  worker takes the earlier of the two.  The worker's millisecond tick bounds
  how early a timer fires; a deadline is rounded up, never down.
- **Counters.**  `struct tcp_counters` gains, in this order:
  `tlp_probes`, `tlp_repairs`, `rack_lost`, `sack_recoveries` (entered by
  IsLost or RACK rather than three duplicates), `undo_events`,
  `spurious_rtos` (F-RTO), `dsacks_in`, `hystart_exits`, `pacing_waits`,
  `paws_drops`, `pmtu_changes`.  They are appended to
  `struct tcp_stats_entry` with `TCP_STATS_VERSION` 3 and a
  `TCP_STATS_HAVE_RECOVERY` bit; `sysctl` prints them.  This changes the
  `net.tcpstats` ABI, which only the in-tree `sysctl` reads.
- **Switches.**  Each feature that changes how a connection behaves has a
  `uint32_t` switch of 0 or 1 under `net.tcp` (`<uapi/sysctl.h>`,
  `tcp_switch_get()` and `tcp_switch_set()`), which the superuser sets for
  every connection from its next decision on: `net.tcp.rack` (3, on),
  `net.tcp.frto` (4, on), `net.tcp.slow_start_after_idle` (5, on),
  `net.tcp.pacing` (6, off), `net.tcp.hystart` (7, on),
  `net.tcp.timestamps` (8, on; new connections only),
  `net.tcp.pmtud` (9, on) and `net.tcp.pmtud_blackhole` (10, on).  The
  other names under `net.tcp` are `net.tcp.congestion` (1, the congestion
  control new sockets start with), `net.tcp.ecn` (11), `net.tcp.syncookies`
  (12) and `net.tcp.fastopen` (13), which take more than 0 and 1 (1.3.9), and,
  in a test build only, `net.tcp.test_loss` (2).  [`sysctl.md`](../specs/sysctl.md),
  `sysctl(7)` and `sysctl(8)` list the same.
- **Test loss hook.**  `CONFIG_TCP_TEST_LOSS` (0 by default, set only by a
  test image's configuration) compiles a drop point into TCP's output and
  input.  In such a build only, `net.tcp.test_loss` takes a rule: the
  direction (data out, acknowledgements in), the remote port it applies to
  (so the test harness's SSH is left alone), and the pattern (every Nth data
  segment, the last data segment before the sender goes idle, a run of K
  segments starting at the Mth of a flight).  A dropped segment is counted
  as sent, as a loss on the wire is.  Production builds do not contain the
  hook; the algorithms under test are the production ones.  QEMU's user
  network loses nothing, so this is how loss recovery is checked in QEMU,
  by the counters (a tail loss repaired without a timeout, a resend undone),
  never by timings; speed and the pauses are checked on real machines only.

#### 1.3.4 Loss detection

- **Marks.**  `struct tcp_pending` gains `lost`.  A hole is an entry with data
  marked lost that the peer has not SACKed and that was not resent again in
  this recovery.  With SACK, NextSeg resends the holes, lowest first (RFC 6675
  rule 1; with RACK off an entry IsLost finds is marked lost too), the oldest
  like any other: it goes whatever the window allows (RFC 6675's step (4.3)),
  from `SND.UNA`, and starts the retransmission timeout afresh once the device
  has taken it.  So the lowest hole always goes first: a receiver whose store
  of segments ahead of the gap is full drops every hole that comes before the
  lowest, and with the lowest sent last each round trip would fill one hole
  only.  The others go while what is in the network (SetPipe, which counts a
  lost entry as out of it) leaves room in the congestion window, with no count
  for each acknowledgement, and one goes when nothing is in the network.  The
  marks are set by RACK; with RACK off by IsLost, a partial acknowledgement
  and the third duplicate acknowledgement; for a resend found lost (a later
  one is SACKed and it is not); and for what is left of an entry acknowledged
  in part (below).  With RACK on the new oldest after a partial
  acknowledgement goes once RACK marks it.  A FIN alone is never a hole: the
  timer sends it, as it sends the oldest entry without SACK, a window probe
  and the timeout's resend.  This holds in the recovery a timeout started as
  well: a timeout clears the marks, so a mark set after it is a loss of the
  go-back-N's own resend (RFC 8985 section 6.2 step 5, RFC 6675 section 5.1),
  and the entries sent again by the go-back-N are the ones in the sent part of
  the ring (the unsent ones go in order by themselves).  Each send also takes
  the connection's next send number (`tx_order`), which breaks RACK's ties
  between equal send times: a resend sent after a later segment in the same
  microsecond is not taken for one sent before it.
- **Entries acknowledged in part.**  An acknowledgement that stops in the
  middle of an entry the go-back-N had made unsent counts the entry as sent,
  and what is left of it goes at once from `SND.UNA` rather than waiting for
  the timeout: in a recovery with SACK as a hole, else as the timer's resend.
  In a recovery with SACK, so does what is left of an entry longer than a
  segment that was sent again, when the acknowledgement crosses into a further
  segment of it.
- **New data behind the holes.**  While holes of a recovery with SACK wait for
  their resend, neither a writer's new segment nor an unsent entry goes,
  whether or not PRR runs (`resend_waits`); with nothing sent outstanding one
  unsent segment still goes.  `tcp_sack_resend` says what the holes wait for:
  the congestion window (the next acknowledgement or the timeout goes on), or
  a device.  A hole the device or the pool refuses, or that pacing or TCP
  Small Queues hold back (the oldest excepted), is resent by the output retry,
  after a refused tail and before the unsent entries; a refused resend does
  not restart the timeout, so a device that never takes it ends at R2.  Once
  no hole is left a pass is asked for what waits unsent, and a writer the
  holes held back is woken.  Nagle's algorithm holds in a recovery too, but a
  short segment the peer SACKs no longer counts as one not acknowledged.
- **The end of a recovery.**  A resend still in flight becomes an ordinary
  segment again, its loss mark with its resend mark, so that the loss
  detection can find it again.  An entry marked lost and not yet resent keeps
  its mark, and the acknowledgement starts the next recovery for it.
- **IsLost (RFC 6675 section 4), with RACK off.**  An entry with DupThresh
  (3) SACKed entries above it, or more than (DupThresh - 1) x SMSS SACKed
  bytes above it, is lost and is marked so; a recovery starts when the
  oldest entry is lost or on the third duplicate acknowledgement.  With RACK
  on, neither starts one (see RACK).
- **Duplicate acknowledgements.**  Without SACK, a duplicate is RFC 5681's:
  it acknowledges nothing new while data is outstanding, carries no data, no
  SYN or FIN, and leaves the window as it was.  With SACK it is RFC 6675's:
  one that acknowledges nothing new and reports a segment newly SACKed,
  whatever its window or payload; one with SACK blocks that report nothing
  newly SACKed (a D-SACK alone) is not; one without the SACK option is
  judged by RFC 5681's rule.  Limited Transmit counts them, and with RACK
  off so does the third-duplicate rule.
- **Limited Transmit (RFC 3042).**  The first and second duplicate
  acknowledgements each let one new segment go beyond the congestion window
  when the peer's window allows, so a small flight still produces the
  duplicates that fast retransmit needs.  It applies with and without SACK.
- **RACK (RFC 8985 section 6).**  With SACK, an entry sent before the most
  recently delivered entry (by `sent_us`, ties by send number) is lost once
  `RACK.rtt + reo_wnd` has passed since its send; otherwise the reordering
  timer (`TCP_LOSS_TIMER_RACK`) is armed for the earliest such entry.
  `reo_wnd` is 0 while no reordering has been seen and either a recovery
  runs or DupThresh entries are SACKed (the RFC's section 6.2 step 4, RACK's
  form of the duplicate threshold); otherwise `min_RTT / 4` times
  `reo_wnd_mult`, which D-SACKs raise (the RFC's section 6.2.4), and never
  more than SRTT.  Reordering is seen when an acknowledgement newly
  delivers, cumulatively or by SACK and taken in ascending order of end, an
  entry never resent that ends below `rack_fack`; an entry SACKed before and
  covered later by the cumulative acknowledgement is not newly delivered.  It
  is also taken as seen when a fast recovery's cut is undone: every resend
  proved needless by D-SACK, or the Eifel detection found that the first
  resend's segment had arrived (Linux's `tcp_try_undo_partial` notes
  reordering on the latter; on the former Linux only keeps the wider window
  longer).  The segments the loss detection took for lost then arrived later
  than the window allowed.  An undone timeout (F-RTO, Eifel after a timeout)
  is not a reordering.  Reordering deeper than SRTT still costs resends, since
  the window never exceeds SRTT.
  When the SACK marks are dropped (a timeout, a peer that reneged),
  `rack_fack` goes back to `SND.UNA`.  Connection state:
  `rack_xmit_us`, `rack_end_seq`, `rack_rtt_us`, `rack_min_rtt_us` (a windowed
  minimum), `rack_reo_wnd_mult`, `rack_dsack_round`, `rack_reordering_seen`.
  With RACK on, a SACK connection's recovery starts only when RACK marks an
  entry lost (RFC 8985 section 9.2 rules out RFC 6675's algorithm alongside
  RACK-TLP; as Linux); the duplicate threshold and IsLost do not start it.
  Peers without SACK keep NewReno with Limited Transmit.
- **TLP on RACK.**  The probe stays as it is (the last segment resent), and
  its outcome is judged as now; with RACK the loss the probe reveals is
  marked by RACK rather than waiting for three duplicates.  Probe timeout:
  2 x SRTT, plus the delayed acknowledgement allowance for a single segment,
  at least 2 ms.
  A probe the device or the pool refuses (a full queue, an empty pool) is
  tried again soon, as a refused resend of the timeout is: after
  `TCP_OUTPUT_RETRY_DEVICE_MS` (`TCP_SEND_RETRY_MS` for the pool, and for a
  second refusal), in `loss_deadline`, unless the timeout comes first.
  Without it the tail it was to find waits for the timeout.  A neighbour
  still being resolved or a hard error does not retry; the probe is lost as
  on the wire.

#### 1.3.5 Recovery and undo

- **PRR (RFC 6937, PRR-SSRB).**  On entering recovery, `prr_recover_fs` is the
  flight, and `prr_delivered` and `prr_out` start at 0; each acknowledgement
  in recovery adds the bytes newly delivered (cumulative and SACK), and the
  sending is allowed `sndcnt` as the RFC computes it, instead of the window
  dropping to ssthresh at once.  The window is ssthresh when recovery ends.
  It applies to a fast recovery, whichever detection started it (RACK with
  RACK on; duplicates or IsLost with RACK off), and to one a repaired probe
  started; not to a timeout.  What an acknowledgement allows and has not gone
  by the next one (`cwnd` less `prr_pipe`) is kept: the next one counts it as
  sent and in the network, so that what is allowed does not depend on how the
  output falls between the acknowledgements.  At the start the window is what
  is in the network until an acknowledgement's step allows more; a recovery
  RACK's reordering timer starts, with no acknowledgement to run that step,
  starts with the window at ssthresh.  New data goes within the same allowance once
  the holes are resent: the writer is admitted by `prr_pipe` and the unsent
  entries against the window PRR sets, and woken for each segment's room, so a
  resend lost again is found by RACK from the segments sent after it (RFC 8985
  section 6.2) rather than by the timeout (RFC 6675 section 4, NextSeg rules
  (1) and (2)).  With nothing sent outstanding one unsent segment
  goes whatever the allowance, as without PRR
  (`tcp_unsent_fits_cwnd_locked`).
- **D-SACK undo (RFC 3708, Linux's `undo_retrans`).**  At the start of a
  recovery the window and threshold before the cut are kept (`undo_cwnd`,
  `undo_ssthresh`, `undo_marker`), and `undo_retrans` counts the resends.
  Each D-SACK that reports a resent entry lowers it; when it reaches 0 every
  resend was needless and the cut is undone.  Without timestamps this is the
  only detection of needless resends.
- **F-RTO (RFC 5682 section 3, SACK variant).**  After a timeout the oldest
  entry is resent, but the others are not rewound at once: if the first
  acknowledgement after it advances `SND.UNA` and the second acknowledges
  new data without SACKing what was resent, the timeout was spurious, the
  window and threshold are restored and the transfer continues; otherwise
  the go-back-N of today follows.  State: `frto_state` (0, 1, 2),
  `frto_highmark`.  It needs new data to send; without it the timeout
  rewinds as today.

#### 1.3.6 Slow start and sending

- **HyStart++ (RFC 9406, `net.tcp.hystart`, on by default).**  Only in the first slow start (the threshold
  still at its initial infinity), as the RFC's section 4.3 asks: a round
  runs to `hs_round_end`, the end of what was sent when it began, and keeps
  the minimum of its first `N_RTT_SAMPLE` (8) per-acknowledgement samples;
  a round whose minimum exceeds the last round's by `clamp(lastRoundMinRTT
  / 8, 4 ms, 16 ms)` enters Conservative Slow Start (growth divided by 4)
  for up to 5 rounds, then congestion avoidance with the threshold at the
  window reached (`hystart_exits`); a minimum back below the one that
  started it returns to slow start.  A loss ends it.  State: `hs_state`
  (`TCP_HYSTART_*`), `hs_round_end`, `hs_last_min_us`, `hs_cur_min_us`,
  `hs_samples`, `hs_css_base_us`, `hs_css_rounds`.  For Reno and CUBIC
  alike (CUBIC's own growth continues after slow start).  Slow start keeps
  RFC 3465's L of two segments.
- **Restart after idle (RFC 5681 section 4.1, `net.tcp.slow_start_after_idle`).**
  New data sent with nothing in flight, after no new data went for longer
  than the timeout (before backoff), starts again from
  `min(cwnd, initial window)`; the threshold keeps at least three quarters
  of the window it had (Linux's `tcp_cwnd_restart`), so slow start takes
  the connection back there.  `last_send_ticks` is kept per connection.
  RFC 7661's non-validated window stays as it is for application-limited
  sending.
- **Congestion window validation (RFC 7661, as Linux 7.2's
  `tcp_cwnd_validate` and `tcp_is_cwnd_limited`).**  Each sending that
  handed the device a segment, or ended with the window full, is measured
  at its end (`tcp_cwnd_validate_locked`): the window is full when it has
  no room for another segment by the measure the sending is held to (what
  was sent and not acknowledged; PRR's pipe in a recovery), or when it held
  a queued segment back.  The measure runs over a window of data, to
  `cwnd_usage_end`, the end of what was sent when it began: within it a
  full window is kept (`cwnd_limited`), and while it is not full the most
  sent and not acknowledged (`cwnd_max_flight`, SACKed bytes too, as
  Linux's `packets_out`); the first sending after the acknowledgements pass
  its end starts the next one.  Reno and CUBIC grow only while
  `cwnd_limited`, or in slow start while the window is less than twice
  `cwnd_max_flight`, so a sending that uses half the window still doubles
  it in slow start and no more; CUBIC notes the unused time so that its
  epoch does not count it.  The writer keeps the ring full to the window,
  so what is sent, not what is queued, is measured: a window the device's
  queue (TCP Small Queues), the peer's window or the application keeps
  from being filled stops at about twice the flight.  Where the window is
  set apart from its growth (the start of the sending, the end of a
  recovery, an undo, a timeout, a smaller segment size, another congestion
  control), the measure starts afresh, not full, with the flight then;
  Linux carries it over.  The resends of recovery and of the timer are not
  measured, as Linux's `tcp_xmit_retransmit_queue` does not.  Linux's slow
  decay of a window unused for a timeout (`tcp_cwnd_application_limited`,
  RFC 2861) is not done.  `net.tcpstats` shows `cwnd_limited` as
  `TCP_STATS_CWND_BLOCKED`.
- **Pacing (`net.tcp.pacing`, off by default).**  A pacing rate of
  `ratio x cwnd / SRTT` (ratio 2 in slow start, 1.2 after, as Linux) and
  `pace_next_us`: each data segment handed to the device for the first
  time or after a timeout's rewind moves it by its bytes over the rate
  (from now, when the sending had fallen behind, so an idle time leaves no
  burst).  A segment goes while `pace_next_us` is no more than a quantum
  ahead of the TCP clock, the quantum being a millisecond or two segments'
  time, whichever is longer, because the worker wakes on a millisecond
  tick; otherwise it stays unsent and the output retry's deadline is set
  to when it may go (`pacing_waits`).  The resends of a recovery's holes wait
  while pacing holds new data, except the oldest's; the timer's resends and
  the tail loss probe are not paced.

#### 1.3.7 Timestamps and buffers

- **Timestamps (RFC 7323, `net.tcp.timestamps`, on by default).**  Offered
  in the SYN while the switch is on (a listener answers a SYN that offers
  them) and used when both ends offer them: `ts_offered`, `ts_on`,
  `ts_recent`, `ts_recent_ticks`, `ts_offset`.  The TSval is a millisecond
  clock plus `ts_offset`, a keyed hash of the four-tuple (the initial
  sequence number's key, RFC 7323 section 7.1), so a later connection of
  the same four-tuple goes on from where the last one's TSval stood; a
  stamp is never earlier than the connection's last (`ts_last_sent`, by
  compare and exchange, as the segments are stamped without the socket
  lock on more than one processor).  Once
  on, every segment but a reset carries the option (two NOPs, kind 8): the
  12 bytes come off `send_mss` (and off the size a Packet Too Big sets), and
  an acknowledgement carries at most 3 SACK blocks.  PAWS drops a segment
  whose TSval is older than `ts_recent` by more than a millisecond (Linux's
  `TCP_PAWS_WINDOW`: a peer stamps its segments on several processors)
  unless that is 24 days old (counted
  as `paws_drops`; one with data or a FIN is answered by an
  acknowledgement); a segment that starts at or before `RCV.NXT` renews
  `ts_recent`.  RTTM: where Karn's rule leaves an acknowledgement no sample,
  the echo gives one (whole milliseconds, at least one, as Linux's
  `tcp_rtt_tsopt_us`) for the timeout estimator only, not for HyStart++.
- **Receiver silly window avoidance (RFC 9293 section 3.8.6.2.2).**  The
  right edge offered moves on only by min(half the buffer, a segment) or
  more, and a window update after a read follows the same segment.  The
  segment is measured from what the peer sends, as Linux measures `rcv_mss`
  (`receive_segment`): before any data the smaller of the offered MSS and
  536, raised at once to the largest payload seen (of a GRO-merged packet,
  its first segment's), at most the offered MSS less the timestamps option
  when it is on, and lowered when two segments in a row without PSH or FIN
  are equal and smaller (a path that carries less).  A step larger than what
  the peer sends would hold the edge every other segment, and the window
  field would move on every acknowledgement.
- **Eifel detection (RFC 3522).**  With timestamps on, a cut that may be
  undone arms it (`eifel_state`): the first resend after a fast recovery's
  cut, or the resend of a timeout F-RTO checks, keeps its TSval (read
  before it goes) and its end.  The first acknowledgement that covers that
  segment decides: a TSecr older than the kept TSval answers the earlier
  sending, so the resend was needless.  Then F-RTO's timeout is spurious at
  once (`spurious_rtos`), or the fast recovery ends with its loss marks
  cleared; either way the cut is undone (`undo_events`), as Linux's
  `tcp_try_undo_loss` and `tcp_try_undo_partial`.  The D-SACK undo stays for
  peers without timestamps and for the resends after the first.
- **Send buffer auto-tuning (`send_auto`, 64-bit machines).**  The send
  buffer starts at 1152 KiB and grows with the congestion
  window to twice it (as Linux's `tcp_wmem`) on each acknowledgement that
  grows the window, up to what the largest ring holds in full segments
  (4096 × `send_mss`); it never shrinks.  The size grown to is kept apart
  (`send_auto_bytes`) from the socket's `send_hiwat_bytes`, and the larger
  of the two is in force while `send_auto` is set, so an `SO_SNDBUF` set
  meanwhile is not overwritten.  `SO_SNDBUF` clears `send_auto` for good,
  and a child of a listener that had it set takes the listener's buffer
  fixed (as with `SO_RCVBUF`).
- **A ring that grows.**  The ring is `send_capacity` entries allocated
  apart from the socket: `TCP_SEND_QUEUE_START` (768) when the socket is
  made, doubling up to `TCP_SEND_QUEUE_MAX` (4096); the 32-bit boards keep
  8.  A writer that finds the ring full grows it when the ring alone holds
  the segment back (the windows and the buffer have room) and the buffer
  is larger than the ring holds in full segments, so the ring follows the
  buffer, and the buffer the window.  A growth adds no more entries than
  half of the standard packets the pool has free for held copies at that
  moment (the pool's free packets less `PACKET_BUF_HOLD_RESERVE`), so a
  second large sender finds as many and the receive queues and the frames
  passing through keep the rest.  The larger ring is allocated with no lock
  held; under the socket lock the entries move into it oldest first
  (`send_first` becomes 0) unless another writer grew it meanwhile, and the
  old ring is freed after.  A pointer to an entry is therefore good only
  while the socket lock is held.  Positions in the ring go through
  `tcp_send_slot()` (one subtraction at the end instead of a remainder).
  `net.tcpstats` reports the ring's size as `send_ring`.
- **The copies taken off the ring.**  `struct tcp_discard`, which carries
  the copies an acknowledgement or a reset takes off the ring to be freed
  after the lock, is a chain through the packets' `next` rather than an
  array the size of the ring (4096 pointers would not fit a kernel stack).
  A copy another holder still has (the device sending it, whose queue may
  chain it through `next`, or a resend in progress) only loses the ring's
  reference there; the last holder's free returns it to the pool.
- **The pool.**  A 64-bit machine's pool is 16384 standard packets (about
  38 MB, `include/kern/net/packet-buf.h`), so one connection can keep
  4096 segments in flight and leave as many to the others.  What follows
  the pool's size grows with it: the network input queue's limit (the
  pool), a datagram socket's largest queue (an eighth of the pool), and
  the receive queues' shared budget (a quarter of the pool).
- **The receive buffer's limit.**  A TCP socket on a 64-bit machine takes
  `SO_SNDBUF` and `SO_RCVBUF` up to 4 MB (`TCP_BUFFER_MAX`, set in the
  socket's `buffer_max_bytes`), and its receive buffer grows by itself to
  that much (`TCP_RECEIVE_AUTO_MAX`), as Linux's `tcp_rmem` and FreeBSD's
  `recvbuf_max` let it reach a few MB: 2.5 Gbit/s over a 10 ms round trip
  takes 3 MB.  Its window scale is 7 (65535 << 7 is just under 8 MB, << 6
  just under 4 MB), so the window goes in steps of 128 bytes.  Every other
  socket (UDP, raw, local, route, packet) and the 32-bit boards' TCP keep
  the common limit of 1 MB (`SOCKET_BUFFER_MAX`, and TCP's scale 5 there).
  A 4 MB buffer counts 4096 packets of the receive queues' shared budget
  (a quarter of the pool, 4096 beyond each queue's own 128), so one
  connection at a time grows to it in full; the next ones grow as far as
  the budget has left.  Between two zedBSD machines the window (4 MB) now
  reaches past the starting ring, so the ring grows.
- **What a packet of the queue holds.**  The window counts
  `SOCKET_STREAM_PACKET_BYTES` (1024) for each packet the queue may still
  take, so every packet but the last must come to hold that many.  A
  segment that does not fit in the last packet gives it only the bytes that
  are missing to 1024, and the rest is queued uncopied; when the last
  packet's bytes lie too near its storage's end for that, they are moved to
  the storage's start first (`socket_stream_tail_settle_locked`).
- **Direct receive into user pages (`recv_user`).**  `read(2)` (for
  nonzero lengths) and `recv(2)`/`recvfrom(2)` on a `SOCK_STREAM` socket
  without an address output or flags beyond `MSG_DONTWAIT` copy straight
  from the receive queue into the caller's pages without a kernel bounce
  buffer (`SYSCALL_SOCKET_BUFFER_MAX`, 64 KiB, per call).  The system call
  checks the bounded range first with `user_range_check()` so an invalid
  destination fails with `EFAULT` before waiting; a `read(2)` longer than
  64 KiB checks only the first 64 KiB that one call can transfer.  The
  protocol (`tcp_recv_user`) waits via `socket_wait_stream()`, pins only the
  pages for `min(queued, remaining)` bytes, takes a matching chain of
  packets under one `socket->lock` hold via `socket_take_stream()`, copies
  each packet directly with `copyout_pinned()`, and returns any unread
  suffix or faulted remainder to the queue head via
  `socket_return_stream()`.  `recvmsg(2)`, `readv(2)`, `preadv(2)`,
  address-returning `recvfrom(2)`, and calls with `MSG_PEEK`, `MSG_TRUNC`,
  or `MSG_WAITALL` keep the buffered `recvfrom` path.

#### 1.3.8 Path and options

- **IPv4 path MTU discovery (RFC 1191, `net.tcp.pmtud`, on by default).**
  TCP sets DF on every IPv4 packet already, and a TCP segment is never fragmented on output (1.4).
  [`icmp.c`](../../src/kern/net/icmp.c) reads a destination unreachable,
  fragmentation needed (type 3, code 4): the quoted IPv4 header must be a
  TCP segment from one of this host's addresses, and the MTU must be
  smaller than the packet refused (an MTU of 0, from a router before RFC
  1191, takes the next plateau of RFC 1191's table below it; less than 552
  is taken as 552, Linux's `min_pmtu`, so a forged message cannot make the
  segments tiny).  `tcp4_path_mtu_quotes_segment()` then finds the
  connection by the quoted addresses and ports and takes the message only
  past the handshake and when the quoted sequence number lies in
  `SND.UNA <= SEG.SEQ < SND.NXT` (RFC 5927 section 4.1; `send_max`, the
  most ever sent, stands for `SND.NXT` as BSD's `snd_max` does).  The MTU
  is kept in a table of 16 destinations in `icmp.c` for ten minutes (RFC 1191
  section 6.3), as ICMPv6 keeps its own tables, and `tcp_path_mss()` takes it for
  later connections; `tcp4_path_mtu_lowered()` cuts the connections to the
  destination at once.  The cut is shared with IPv6's Packet Too Big
  (`tcp_path_mss_lower_locked()`): the segment size less the timestamps
  option, the entries already sent that are larger unsent again from the
  first of them and sent cut, not counted as a loss, and `pmtu_changes`
  counted.  An oldest entry the peer acknowledged a part of is not unsent
  again: it stays sent, and the timer resends what is left of it from
  `SND.UNA` at once, so the end of what was sent (`tcp_sent_end_locked()`)
  is never before `SND.UNA`.  The 1460-byte cap towards a
  gateway stays as the starting point.  With the switch off, the messages
  are ignored.
- **IPv6 path MTU discovery (RFC 8201).**  A Packet Too Big is taken only when
  it quotes a packet this host sent and could not have fitted the MTU it
  gives.  A TCP segment must be one of a connection's past its handshake,
  with its sequence number in the unacknowledged data (RFC 5927 section 4.1;
  `tcp6_path_mtu_quotes_segment()`); a UDP datagram must have a socket it
  could have come from (`udp6_path_mtu_quotes_datagram()`); an echo request,
  an open raw ICMPv6 socket (`icmp6_raw_sends()`).  A quoted packet whose
  next header is an offset-zero fragment header steps past those 8 bytes
  to read the upper-layer header; any non-zero fragment offset, other
  extension header, or quote too short to show those fields is ignored,
  and a router quotes as much as 1280 bytes hold (RFC 4443 section 3.2).
  `icmp6.c` keeps what TCP's segments
  taught apart from what the others did (two tables of 16 destinations kept
  for ten minutes): everything sent to the destination respects the first,
  and TCP does not use the second, for which less can be checked.  IPv6
  output fragments UDP datagrams and ICMPv6 echo requests/replies larger
  than the path MTU up to the reassembly payload limit (65535 bytes), while
  TCP, MLD, neighbor discovery, and ICMPv6 errors larger than the path are
  refused with `EMSGSIZE`.  A message giving an MTU under 1280 is ignored,
  and `net.tcp.pmtud` does not apply.
- **Black hole fallback (`net.tcp.pmtud_blackhole`, on by default;
  Linux's `tcp_mtu_probing` = 1).**  When the retransmission timeout of a
  full-sized segment fires the second time in a row past the handshake, with
  the timer's resend before it having been taken by the device, the
  connection's segment size falls to 1024 bytes (`TCP_BLACKHOLE_MSS`, less
  the timestamps option, Linux's `tcp_base_mss`) and the resend and the
  segments after it are cut to it.  What counts is the same oldest segment
  (`blackhole_sequence`, started over when `SND.UNA` moves) and the timer's
  resends the device took (`blackhole_resends`, `TCP_BLACKHOLE_RESENDS`):
  a resend refused by the device or the pool, or lost for a neighbour still
  being resolved, never left the host, and another segment's timeout is
  another run.  It stays for the
  connection (no upward probing; PLPMTUD, RFC 4821, is not done) and counts
  in `pmtu_changes`.
- **A send the device or the pool refuses is sent again, not dropped.**  The
  output retry sends an entry that was refused whole (it stays unsent, with
  those behind it).  An entry sent in pieces because the segment size fell
  below its length (a Packet Too Big, the black hole fallback) whose later
  piece is refused is sent, and the refused tail is owed: the entry's
  `owed_offset` marks where it starts, `send_owed` says some entry owes one,
  and the output retry sends the tails before the unsent entries
  (`tcp_send_unsent()`), then the entries, in order.  This holds for a first
  sending, the timer's resend and a recovery's resend; a tail loss probe the
  device refuses is timed again (see "TLP on RACK").  A piece refused
  because its neighbour is being resolved, or for a lasting error, is lost as
  on the wire and left to the timer.  After a timeout, F-RTO's fall back
  likewise leaves an oldest entry the peer acknowledged a part of sent, and
  has the timer resend it from `SND.UNA`.  A tail loss probe is one segment,
  the last the connection's size holds (Linux's `tcp_send_loss_probe`).
- **A floor under the peer's MSS.**  However small the MSS a peer's SYN
  offers, a connection sends segments of at least 48 bytes
  (`TCP_SEND_MSS_MIN`, Linux's `tcp_min_snd_mss`, which it added for
  CVE-2019-11479), less the timestamps option: an offer of a few bytes
  would otherwise cut every write into as many packets of the shared pool.
- **`TCP_MAXSEG` (Linux's and FreeBSD's number 2).**  An int from 88 to
  65535 kept as `user_mss`: `tcp_path_mss()` caps both the MSS a SYN offers
  and the size the connection starts with by it; on an open connection a
  smaller value cuts `send_mss` at once (less the timestamps option); it
  never raises them.  A child of a listener takes the listener's.  Reading
  gives `send_mss`, before the connection has one the cap, or else 536, as
  Linux gives it.
- **`TCP_INFO` (FreeBSD's number 32 and `struct tcp_info`,
  `include/uapi/tcp-info.h`).**  Read only, cut to the length given (the
  socket option buffer of the system calls is 256 bytes for it).  The
  fields FreeBSD fills are filled from the same fields as `net.tcpstats`:
  the state in FreeBSD's `TCPS_*` numbers (this stack's enum differs, so
  the header defines them), `TCPI_OPT_*`, the window scales, the timeout
  and the round trip in microseconds (`tcpi_rttmin` from RACK's five-minute
  minimum), the sizes, windows and sequence numbers, the resends, segments
  out of order, zero windows sent and tail loss probes (with their bytes,
  a count kept for it), the SACK blocks held, the duplicate
  acknowledgements in a row, and the time since payload last arrived
  (`last_data_in_ticks`).  The fields with two underscores stay 0, except Accurate
  ECN's byte counts (1.3.9), and so do the TOE ones.  The fields are
  tabulated in [`tcp.md`](../specs/tcp.md).

#### 1.3.9 Congestion signals, handshake and offloads

This comes in three steps, in this order:

- **Step 7:** ECN, AccECN and BBR. Built (`tcp.c`, `tcp-bbr.c`).
- **Step 8:** SYN cookies, TCP Fast Open, and a larger listen backlog. Built (`tcp.c`, `tcp-cookie.c`).
- **Step 9:** serialized output for each connection, TSO of IPv4, GRO of TCP over IPv4 and TCP Small Queues (built; TSO and GRO are off by default, TCP Small Queues are on by default).

Each step is checked on its own. The last part of this section lists what each step needs from an interface that drivers or user programs share; each item is approved before the step that adds it.

**ECN (RFC 3168), `net.tcp.ecn`.**
- Values of the switch, as FreeBSD 15.0's `net.inet.tcp.ecn.enable`. 0 is off. 1 asks for ECN and accepts it. 2 only accepts it (the default). 3 asks for AccECN and accepts AccECN or classic ECN. 4 accepts AccECN or classic ECN and asks for neither. A connection takes the value when it opens (`ecn_mode` on the active side); one already open keeps what its handshake agreed (`ecn_on`).
- Negotiation:
  - An ECN-setup SYN carries ECE and CWR. An agreeing SYN-ACK carries ECE without CWR.
  - A SYN-ACK with both ECE and CWR comes from a reflecting middlebox; it is not ECN agreement unless AccECN was asked for.
  - If the ECN-setup SYN times out, the next SYN goes without ECN (RFC 3168 section 6.1.1.1). Once that has happened, `ecn_on` is never set for the connection, even if a late SYN-ACK says yes.
  - On the passive side, a resent SYN-ACK goes without ECN flags (or the AccECN option). The server keeps its feedback mode but marks none of its own data from then on (`ecn_ect` cleared), because the client may have taken the plain SYN-ACK.
- Which segments carry ECT:
  - Only new data segments carry ECT(0). `tcp_output_segment` decides at each send from its `output` argument (`TCP_OUTPUT_NEW_DATA`: the first sending of an entry, by `tcp_send_segment_carried` or by `tcp_send_unsent` for an entry not rewound). Nothing is stored on the ring copy.
  - SYNs, pure acknowledgements, window probes, rewound entries sent again by `tcp_send_unsent`, timer and SACK resends, and tail loss probes go Not-ECT (RFC 3168 sections 6.1.4, 6.1.5 and 6.1.6).
  - TCP keeps owning the two ECN bits; `IP_TOS` and `IPV6_TCLASS` still cannot set them.
- Receiving a mark:
  - IPv4 and IPv6 input record the received ECN field (2 bits, `packet->ecn`) on every packet, not only for sockets that asked for the traffic class; packet copies keep it.
  - Reassembly (1.4) combines the field of IPv4 and IPv6 fragments as RFC 3168 section 5.3 says, and input reads it from the reassembled header.
  - The receiver sets ECE on everything it sends from a CE packet until a segment with CWR arrives (`ecn_ece`, read by the output without the socket lock).
- Reacting to ECE. The sender reacts at most once per round trip: not again before what was sent at the last cut (`ecn_recover`) is acknowledged. It cuts the window as for a loss: Reno halves the flight, CUBIC uses its beta, and with SACK, PRR spreads the reduction until `ecn_recover` is acknowledged (the window does not grow meanwhile). It resends nothing.
  - It sets CWR on the first sending of its next new data segment (`ecn_cwr`).
  - ECE ends HyStart++'s slow start.
  - A mark during a loss recovery or F-RTO's check cuts nothing more but turns off every undo for the episode (D-SACK, Eifel, F-RTO; `ecn_no_undo`), because the cut answers congestion that really happened. It is not a loss for RACK or F-RTO.
- `TCP_INFO`:
  - fills `TCPI_OPT_ECN` (and `TCPI_OPT_ACE`);
  - fills `tcpi_received_ce` (CE packets received) and `tcpi_delivered_ce` (the marks the peer reported: under RFC 3168 one for each ECE the sender reacted to).
- `net.tcpstats` (version 4, `TCP_STATS_HAVE_ECN`): `ecn_state`, `ce_in`, `ce_delivered`, `cwr_out` and `ecn_cuts`.

**AccECN** (Accurate ECN feedback, RFC 9768).
- Negotiation uses AE, CWR and ECE in the SYN (table 2 of the RFC). AE is the low bit of the data-offset byte, which `tcp_output_segment` now writes whole, so the output sets that bit itself.
  - The server agrees to AccECN for a SYN with all three flags, or any combination but none and CWR with ECE (section 3.1.3), when `net.tcp.ecn` is 3 or 4; with 1 or 2 it answers an AccECN SYN with classic ECN.
  - The SYN-ACK echoes the IP ECN field the SYN came with.
  - The client takes classic ECN from (0,0,1), no ECN from (0,0,0) and the reflection (1,1,1), and AccECN from the rest, (1,0,1) counting as the field unchanged.
- Feedback:
  - The receiver keeps r.cep (from 5), r.e0b and r.e1b (from 1) and r.ceb, counting every acceptable non-SYN packet and its payload by codepoint. Every non-SYN segment carries r.cep's low three bits in ACE.
  - The client's pure acknowledgements carry the handshake encoding of the SYN-ACK's IP ECN field (table 3) until data arrives; a CE on the SYN-ACK raises r.cep to 6 once.
  - The server reads the ACE of the pure acknowledgement without SACK that completes its handshake by table 4: 0 means it marks nothing and does not respond; a CE is congestion (s.cep becomes 6).
  - An acknowledgement is sent at once for a data segment marked CE after one that was not (Change-Triggered ACK), and when two CE marks (three without data owed) arrived since the last acknowledgement (Increment-Triggered ACK). A segment that GRO merged counts as each of its packets (when GRO is on).
  - The sender reads ACE only from an acknowledgement that delivered data (newly acknowledged or SACKed bytes), so one overtaken on the way cannot wind the count. Over more than seven delivered packets ACE may have wrapped: the sender takes the safe reading of appendix A.2.1 unless the AccECN option's CE bytes show the small count right (A.2.2, with Linux's reading of no CE bytes).
  - The AccECN option (kind 172, order 0, all three 24-bit fields, after a NOP) goes on the first SYN-ACK and on pure acknowledgements without SACK blocks when a byte counter moved since the last option, or on the client's acknowledgement of the SYN-ACK. It gives way to SACK blocks and is never on data segments; when it does not go, the ACE counter alone carries the feedback. The receiver of the option reads both orders and any length.
- Fallbacks:
  - A mangled field on the handshake (the SYN or SYN-ACK, both sent Not-ECT, reported as arriving otherwise) stops that end marking its data; it still feeds back and still responds (section 3.2.2.3).
  - A timed-out AccECN SYN is resent without ECN flags; a resent SYN-ACK goes without flags or option.
  - A peer that answers classic ECN gets classic ECN.
  - Without an option from the peer, ACE is read the safe way (section 3.2.3.2.3).
- The AccECN byte fields of `struct tcp_info` keep FreeBSD 15.0's names (`__tcpi_*_bytes`) and are filled under AccECN: the payload bytes received with each codepoint, and those the peer's option reported.

**BBR (selectable; meant to become the default).**
- zedBSD is mainly a client, so BBR is meant to become the default congestion control. CUBIC stays the default until BBR has passed the checks on real machines. Switching is then one line: `CONFIG_TCP_CC_DEFAULT` in `tcp.c` changes from `TCP_CC_CUBIC` to `TCP_CC_BBR`.
- So that the switch stays one line, BBR has no other default-dependent setting. It needs no switch of its own to be usable, it paces whatever `net.tcp.pacing` says, and every connection gets the rate-sample fields whatever its congestion control. When the default changes, only the texts that name the default change with it: sysctl(7), ipv4.4 and this section.
- A third congestion control, `"bbr"` (`TCP_CC_BBR`, 2), chosen with `TCP_CONGESTION` or `net.tcp.congestion`.
- It follows the IETF's BBR draft, draft-ietf-ccwg-bbr-07 (BBRv3), not Linux's in-tree BBRv1.
- The model is in a file of its own (`tcp-bbr.c`), apart from TCP's state, and is checked on the host with a simulated path (`tcp-bbr-host`). `tcp.c` feeds it and takes its window and pacing rate.
- Rate samples (draft section 4.1.2). Each ring entry keeps, at each sending: `rs_delivered`, `rs_delivered_us`, `rs_first_sent_us`, `rs_app_limited`, `rs_in_flight` and `rs_lost`. The connection keeps C.delivered, C.delivered_time, C.first_send_time, C.lost and C.app_limited. Each acknowledgement makes its sample from the newest entry it delivered, cumulatively or by SACK. The sending is marked application-limited at a write and at each acknowledgement when nothing is unsent, the flight is below the window and no recovery runs.
- The hooks. Under BBR, `tcp_bbr_ack` runs at the end of each acknowledgement that delivered or lost data and sets the window; Reno's and CUBIC's growth, HyStart++, PRR and the restart after idle are not used. Its sample's `cwnd_limited` is the draft's C.is_cwnd_limited, the window full in the current window of data (`cwnd_limited` of the window's validation, 1.3.6), which lets ProbeBW_UP raise `inflight_longterm` and resets the bandwidth estimate's plateau while the bound limits the sending. A RACK loss is `tcp_bbr_lost`; the start of a recovery or a timeout is `tcp_bbr_recovery_enter` (a timeout counts nothing in flight, so one segment goes), its end `tcp_bbr_recovery_exit`, and an undo (D-SACK, Eifel, F-RTO) `tcp_bbr_spurious`. Each sending is `tcp_bbr_transmit`, which restarts from idle.
- Pacing. BBR always paces at its own rate, whatever `net.tcp.pacing` says. Its window is a cap (`cwnd_gain` times the bandwidth-delay product).
  - Pacing wakes on the network worker's millisecond tick, so BBR's gain cycle is only as fine as that.
  - On fast links BBR sends a burst per tick, within its quantum.
- ECN. BBRv3's ECN response is meant for L4S-style marking. With RFC 3168 ECT(0), this BBR treats a mark as a loss signal of its round only, once per round trip.
- `net.tcpstats` gives its state, the bandwidth its model uses and its minimum round trip (`TCP_STATS_HAVE_BBR`, `TCP_STATS_CC_BBR`).

**Listen backlog and SYN cookies (RFC 4987), `net.tcp.syncookies` (12).**
- The backlog limit (`TCP_LISTEN_BACKLOG_MAX`) is 128. The half-open children count against it (`half_open_count + accept_count`).
- When cookies are used:
  - only when the half-open children alone fill the listener's backlog, never because the application accepts slowly;
  - a valid cookie ACK that finds the accept queue full is dropped (the peer resends it), as Linux does.
- Switch values, Linux's `tcp_syncookies`: 0 never, 1 under that condition (the default), 2 always (for tests).
- The cookie is the SYN-ACK's ISN (`tcp-cookie.c`, apart from TCP's state and checked on the host by `tcp-cookie-host`):
  - the top 5 bits: a count of 64-second steps;
  - the next 3 bits: an index into a table of MSS values (FreeBSD's `tcp_sc_msstab`: 216, 536, 1200, 1360, 1400, 1440, 1452, 1460), the largest not above the peer's offer (536, or 1220 over IPv6, without one);
  - the low 24 bits: a keyed hash of the four-tuple, the peer's ISN, the whole count and the index.
- The hash is BLAKE2s, keyed with `tcp_isn_key()`, with the domain byte `TCP_TUPLE_HASH_COOKIE`. It runs over the segment's addresses (`tcp_segment_tuple`, laid out as `tcp_tuple_layout` lays out a connection's), because no endpoint exists yet.
  - The key is replaced once, when the random generator is seeded. Cookies from before that point fail, and the peer simply retries.
- Options that survive. Only when the peer offered timestamps (and `net.tcp.timestamps` is on) do the low six bits of TSval carry them, in Linux's layout:
  - window scale (4 bits; all four set: none);
  - SACK-permitted (1 bit);
  - ECN (1 bit). Accurate ECN is restored as RFC 9768 section 5.1 says: when the ACK's ACE is 2 to 7 and `net.tcp.ecn` takes Accurate ECN, classic ECN otherwise.
  Without timestamps, the cookie SYN-ACK offers none of these, so neither end assumes them. The TSval is never above the clock, so the child's later TSvals are not below it.
- The SYN-ACK goes through a stateless output path (`tcp_syncookie_send`), like `tcp_send_reset`, because `tcp_output_segment` needs an endpoint. Its segment size comes from the route as a connection's would (`tcp_path_mss_to`, with the listener's `TCP_MAXSEG`), its window is what the listener's buffer gives a child (up to 65535), and it carries no Fast Open or Accurate ECN option.
- The completing ACK (`tcp_syncookie_ack`):
  - A listener tries an ACK that matches no connection as a cookie only within two steps (128 s) of the last cookie it sent (always under 2); one that does not check is refused and answered with a reset, as before.
  - It validates if its acknowledgement minus one checks within two count steps, against SEG.SEQ - 1 as the peer's ISN.
  - It creates the child as `tcp_passive_syn` would (`tcp_child_inherit_locked`: `tos`, `tclass`, `user_mss`, the buffers, keepalive, the congestion control and the rest), in SYN_RECEIVED with its sequence space starting at the cookie, and its window, edge and segment size those of the cookie SYN-ACK.
  - The ACK then goes to the child, which completes the handshake. An ACK with data or a FIN that completes a handshake (cookie or not) goes on as a segment of the established connection, not dropped for the peer to resend.
- Each listener counts the cookies it sent, accepted and refused (`net.tcpstats`).

**TCP Fast Open (RFC 7413), `net.tcp.fastopen` (13; bit 1 client, bit 2 server, Linux's values; default 0).**
- The socket option is FreeBSD's: `TCP_FASTOPEN` (1025), an int or `struct tcp_fastopen` (`enable`, and a 16-byte `psk`). Setting it fails with EPERM while `net.tcp.fastopen` allows neither side, or on a listener while it does not allow the server, and with EINVAL past connecting. Programs opt in for each socket, because data in a SYN may be replayed.
- The option is kind 34; this end's cookies are 8 bytes. It goes only on a first SYN or SYN-ACK (never a resent one), and only where it fits beside the other options.
- Server side.
  - Cookie: SipHash-2-4 of the client's address (4 or 16 bytes) under a key of TFO's own, as FreeBSD makes it. The key is made at the first SYN that asks for Fast Open and replaced every 120 s; the previous key still checks cookies for one period (FreeBSD's autokey and two keys).
  - Every SYN with the option to a listener with Fast Open gets the client's cookie, made afresh, in the SYN-ACK.
  - A SYN with a valid cookie and data. Its data is queued to the child, the SYN-ACK acknowledges it, and the child goes on the accept queue while still in SYN-RECEIVED (`tfo_early`). It can be read at once; a write waits until the handshake ends (or fails with EAGAIN when it may not wait).
  - At most 64 such children wait for their handshake at once, system-wide (RFC 7413's PendingFastOpenRequests; FreeBSD's limit is half the listen queue, per listener). Past it the SYN is a plain handshake.
  - A handshake that then fails: a reset or timeout ends the child, and an application that accepted it sees the error on its socket.
  - Ignoring data: data in a SYN answered with a SYN cookie, with an invalid cookie, or past the pending limit is not taken; the client sends it again after the handshake.
- Client side, as FreeBSD's:
  - `connect` on a socket with `TCP_FASTOPEN` sends a cookie request (the option with no cookie) and no data.
  - `sendto` with the address on such a socket is an implied connect. With a cookie cached for the server, the SYN carries it (or, with a PSK, SipHash-2-4 of it under the PSK) and the first bytes, up to the cached segment size and this end's own, less 40 bytes for the SYN's options. The rest, and all of it without a cookie, go once the handshake is done: a blocking call waits; a non-blocking one returns what the SYN took, or EINPROGRESS. FreeBSD's way; `connect` followed by a write does not put data in the SYN.
  - A cache of 16 servers (address and port, the least recently used replaced) holds their cookies and segment sizes. A SYN-ACK without the option disables Fast Open to that server for 900 s (FreeBSD's path disable time).
  - A retransmitted SYN drops the data and the cookie option. A SYN-ACK that acknowledges the SYN but not its data has the data sent again at once as the first segment.
- `TCP_INFO` fills `TCPI_OPT_TFO` while `TCP_FASTOPEN` is on. `net.tcpstats` counts the cookies sent, the SYN data taken and the fallbacks.

**The congestion control of an accepted connection.** A child takes the listener's congestion control only when the listener chose it with `TCP_CONGESTION` (`cc_chosen`); otherwise it takes `net.tcp.congestion` as it is when the SYN comes, as Linux does. A listener that never chose one therefore follows a later change of `net.tcp.congestion` for the connections it accepts afterwards.

**Serialized output, TSO and software GSO (step 9; TSO is built for IPv4 and off by default).**
- Serialized output first (built). Every segment of a connection is built and handed to the device under the connection's output lock (`output_lock`, a mutex taken by `tcp_output_segment` with no socket lock held), so the device takes them in the order their headers were written.
  - Before it, `send_flushing` already kept new data in order: only the writer's own send and the network worker's `tcp_send_unsent` hand new data to the device, one at a time. TCP input, the timers and the output retry all run in the one network worker, so resends were in order with one another. What could pass one another were the writer's or the reader's segments and the worker's (acknowledgements, window updates, resends), whose TSvals only the `ts_last_sent` compare-and-exchange kept in order.
  - The lock is a mutex because a driver's transmit may sleep (USB and Wi-Fi). It adds no new wait to the worker: the holder waits only on what the worker would wait on if it sent the segment itself (the route, the pool, the driver).
  - The lock orders what could pass one another: the writer's or the reader's segments and the worker's. Whether it removes the needless resends seen on one real path (each drew a D-SACK, which needs data that arrived out of order) has not been measured.
- The super-segment (a TSO packet, `PACKET_BUF_TX_TSO`).
  - It is a newly allocated header packet holding the headers. It owns an array of `{packet reference, offset, length}` (`frags`, at the end of its own storage, at most `PACKET_BUF_FRAGS_MAX`): one `packet_buf_ref` on each ring copy, taken under the socket lock and released when the device frees the packet (`packet_buf_free` releases the fragments with it).
  - The ring copies are never written. Their payload is read at `storage + payload_offset`, which is unaffected by an earlier send's headers. A copy is lent only at its first sending by the network worker, when no write can append to it any more.
  - Where: `tcp_send_unsent`, after it marked the first unsent entry sent, extends it (`tcp_tso_take_locked`) with the entries after it that may go now, marking each sent. The writer's own send of a lone entry stays one segment.
  - Only full-size entries (equal to `gso_size`, the segment size) are chained, sent for the first time; the last may be shorter, and one that is shorter or carries FIN ends the packet.
  - At most 64 KB including the headers, and within the device's `tso_max_bytes` (the frame, Ethernet header included) and `tso_max_segments`.
  - FIN and PSH go only on the last segment (the header carries them; the device keeps them there only). CWR, and any segment under Accurate ECN (whose ACE counter lies in the flags), go only through a device that advertises TSO with ECN; otherwise those segments go one by one.
  - `packet_buf_free`, `copy`, `copy_region`, `physical` and `checksum_finish` get defined behaviour for such a packet (released, refused, refused, the headers only, left alone); `packet_buf_total_length` counts the fragments. Only a device that advertises scatter-gather and TSO4 is given one (`net_device_transmit` refuses it otherwise with `EOPNOTSUPP`); loopback and Wi-Fi never advertise them, ARP and neighbour discovery never hold one (`EOPNOTSUPP` while the next hop is unresolved), and packet sockets only see received frames.
- What TCP and IP change for it:
  - The connection keeps what the device of its cached IPv4 way takes of TSO (`route_tso_bytes`, `route_tso_segments`, `route_tso_ecn`), recorded with the way and valid while it is.
  - The TCP pseudo-header partial sum leaves the length out under TSO.
  - `ipv4_output_routed` accepts a payload above the MTU only for TSO packets, writes the total length with the fragments, and moves the IPv4 identification past the segments the device numbers.
  - Resends, probes and the test loss hook never use TSO; test builds turn it off.
  - A super-segment is no larger than what the windows allow. When pacing is on, it is also no larger than the pacing rate times 1 ms (Linux's TSO autosizing); with pacing off, the bound is the congestion window over 8. Never fewer than 2 segments (Linux's `tcp_min_tso_segs`).
  - Refusals. `EOPNOTSUPP` (another device, an unresolved next hop) makes every entry of the packet unsent again, the last first, and the rest of that pass sends one segment at a time. A device or pool without room makes them unsent again for the output retry, as for one segment. Otherwise the entries are in flight as the segments the device makes, and `net.tcpstats` counts the packet in `tso_frames`.
- IPv6. Not built: TCP makes TSO packets for IPv4 only. TSO6 would also need an IPv6 transmit checksum capability (`NET_DEVICE_CAP_TX_CSUM_IPV6_TCP`), which no driver offers yet.
- Drivers. A frame of a TSO packet is several descriptors on the transmit ring, so the drivers that offer TSO write OWN on the first descriptor last, reclaim descriptors one at a time as the controller gives each back, and keep the packet reference on the last slot (sections 1.2 and 1.2.1). The large-send bits come from the vendors' or other systems' drivers, marked "Value referenced". FreeBSD's `re(4)` keeps TSO off by default, reportedly over corrupt segments, so each driver advertises TSO only when its boot parameter is given, to be tried on the machine's own controller.
  - Order: `rtl8168.c` (`rtl8168.tso=on`, section 1.2) and the Intel 82574L (`intel-gbe.tso=on`, section 1.2.1; not yet run on a controller), both off by default; none for the I219 (its errata); the RTL8125 family has none.
- Software GSO is dropped. Each segment already has its own packet, the route is cached (`tcp_route_cached`), and the headers of each frame are built anyway, so a software split before the driver saves nothing.

**TCP Small Queues (built).** On by default through every device that gives its packets back; the boot token `tcp.tsq=off` turns it off (`tcp.tsq=on` is accepted and means the default; `kernel-boot-parameters.md`, section 12), where a segment is handed to a device uncounted, as through a device without completions. A connection keeps no more than about a millisecond of its data in a device's queue, so a fast sender does not fill the transmit ring (on a 1 Gbit/s Intel controller, a bulk send was refused tens of thousands of times per 256 MiB before), and what it holds back waits in TCP, where it costs nothing, instead of being built, refused and rewound (`tcp_mark_sent_locked`'s effects are not undone by a refusal). Linux 7.2's TSQ is the model.
- What counts. Only a device that gives back every packet its transmit accepted, through `net_device_tx_done`, once it no longer reads it (`NET_DEVICE_CAP_TX_DONE`): `intel-gbe`, `rtl8168`, `usb-rtl815x` and `intel-wifi` on the AX211 (through the WLAN layer, which holds each data packet until the driver reports it) now. Through any other device nothing is counted or held.
  - `tcp_output_segment` counts every segment with payload (first sendings, resends, probes; not pure acknowledgements, as Linux does not) against the connection's `tsq_state` before it hands the segment over: the packet carries `tx_done` = `tcp_tsq_done`, `tx_owner` = the connection and `tx_bytes` (its TCP header and payload, a TSO packet's fragments included).
  - The bytes come back once, at the first of `net_device_tx_done`, `packet_buf_tx_done` and the packet's last free. `tcp_output_segment` keeps a reference across the hand-over, so a refusal anywhere on the way (route, neighbour, device) gives the bytes back at once.
  - `usb-rtl815x` gives a packet back once it is copied into a transfer's block, as Linux's `r8152` frees each buffer in `r8152_tx_agg_fill`; the four transfers are the device's own queue.
- The limit. `max(2 segments, rate >> 10)` bytes (about a millisecond), at most 4 MiB (`tcp_limit_output_bytes`'s default in Linux 7.2), and 4 MiB until a round-trip sample gives a rate (Linux's `sk_pacing_rate` starts at ~0). The rate is Linux's pacing rate, kept for every connection whatever `net.tcp.pacing` says: the window, or the flight when larger, over the smoothed round trip, times 2 while the window is under half the slow start threshold and 1.2 after (`tcp_update_pacing_rate`). BBR uses its own pacing rate. Linux's floor is twice the buffer's size; here it is two segments. A resend of an entry made unsent again may keep twice the limit, as Linux's `tcp_xmit_retransmit_queue` passes `tcp_small_queue_check` a factor of 1.
- The bound by the device. Linux's limit leaves any excess to the qdisc in front of the driver, and byte queue limits keep the ring itself short. Here the device's own queue is all there is, and the limit can be more than that queue holds: the round trip that divides the rate includes the wait on the ring, so with Q bytes queued the limit settles near sqrt(window × ratio × line rate / 1024). On a 1 Gbit/s Intel controller (255 frames, about 377 KB counted) that passes the ring once window × ratio passes about 1.24 MB, for example a window of 620 KB at ratio 2 after an undo restored an infinite slow start threshold. The ring then stays full, and every worker pass was refused again (up to 170000 refusals for a 1 GiB send). So when a device refuses a counted segment because its queue is full (`ENOBUFS` or `EBUSY`, seen in `tcp_tsq_settle`), the connection takes half of what the devices hold of it at that moment as a bound (`tsq_ceiling`, under the socket lock). The bound grows by one segment per smoothed round trip, as a window grows after it was halved, so it finds again the room that other connections or another route give back, and it stops binding past 4 MiB. The limit is the smaller of Linux's limit and the bound, never under two segments; resends are not doubled past the bound. A refusal while the devices hold nothing of the connection (the queue full of other frames) sets no bound. After a refusal, the next pass is held by TSQ and waits for a completion instead of being refused again. A host model of the controller (`tsq-limit-host`) gives about one refusal per growth cycle (5 in 2 s against 120000 without the bound) at the same rate, and the queue's delay falls from 3.3 ms to 2.6 ms.
- What it holds. New data, and at twice the limit the resend of entries made unsent again (a timeout's rewind) and the resends of a recovery's holes: `tcp_send_unsent` before each entry or TSO packet, the writer's own send of a lone entry, and `tcp_sack_resend` before each hole but the oldest. The timer's resends, the oldest hole's and the probes always go. With at most one entry in flight nothing is held, as Linux's `tcp_rtx_queue_empty_or_single_skb` says, since no acknowledgement may come to send it.
- Holding and waking. Holding sets `TCP_TSQ_THROTTLED` in the same compare-and-exchange that read the count, and the output retry on the worker's next pass, with `TCP_SEND_RETRY_MS` (10 ms) as the latest should no completion come. The completion (`tcp_tsq_done`, in the driver's context) subtracts its bytes and clears the flag in one compare-and-exchange on the same word, then wakes the network worker if the flag was set. Count and flag share one word so neither side can miss the other's change.
- Lifetime, as Linux's `sk_wmem_alloc`. The completion touches the connection only in that one atomic step. `tcp_close` frees the connection at once when no byte is in a device; otherwise it sets `TCP_TSQ_DEAD`, puts the connection on a list, and the network worker frees it on the first pass after the last byte came back (`tcp_tsq_reap`; the completion that takes the count to 0 under `TCP_TSQ_DEAD` wakes it). Everything else the connection held is released at close as before.
- No counter or sysctl is added; the effect shows as `send_refused` and the device's `tx_dropped` staying near 0.
- A packet a device holds when its link goes down would keep its bytes counted, and its connection throttled even on another interface, until that device gave it back. So the drivers that report completions give such packets back at link down: `intel-gbe` and `rtl8168` restart the controller when frames are left on the ring, and `usb-rtl815x` drops the frames waiting for a transfer (section 1.2).

**GRO (software, TCP over IPv4; built); no LRO.** Off by default; the boot token `ipv4.gro=on` turns it on (`kernel-boot-parameters.md`, section 12), and without it IPv4 input merges nothing and every segment goes to TCP alone.
- Where. The network worker takes frames one at a time from one input queue shared by all devices. When IPv4 input (`ipv4.c`, `ipv4_gro`) has found a TCP segment valid and for this host, it looks at the frames queued behind it and takes the ones that follow it (`net_input_take_following` in `core.c`, `ethernet_input_take_following` in `ethernet.c`). It merges only frames already in the queue, so it adds no latency. Each frame taken still goes to the packet sockets on its own, as `ethernet_input` would give it, before IP looks at it.
- What may head a merge: a segment that is not shared and did not come round the loopback, without IPv4 options or frame padding, carrying payload, whose flags are ACK with at most ECE and CWR, whose options are none or NOP, NOP and timestamps, and whose checksum holds.
- What may follow it. The next queued frame merges when all of these hold:
  - it came from the same device with a byte-identical Ethernet header;
  - it carries payload, so duplicate acknowledgements are never merged;
  - its sequence number is where the merged payload ends;
  - its IPv4 header is byte-identical except for length, identification and checksum, which keeps the ECN field equal; the frame length matches the IP length, and the header checksum holds;
  - its TCP header has the same ports, acknowledgement, data offset byte (header length and AE), window and option bytes (so the same timestamps), and the head's flags, with PSH allowed on the last;
  - its TCP checksum holds, checked by the device or now (a corrupt one is dropped, as TCP would, and ends the merge);
  - the merged IP length stays within 65535 and the packet within 64 segments.
  Anything else ends the merge, and so does a PSH. SACK blocks, the AccECN option, SYN, FIN, RST and URG never merge.
- The merged packet:
  - the head keeps its own segment; each merged one hangs from `gro_next`, at its payload, its own headers left in front of it;
  - the head's IP length is rewritten to count them all (with a new header checksum), and IP input records it in `l3_length`, while trimming the head to its own datagram;
  - head and merged segments carry `PACKET_BUF_RX_CSUM_IPV4` and `PACKET_BUF_RX_CSUM_L4`; the head carries the segment count (`gro_segs`);
  - `packet_buf_free` of the head frees the merged segments too.
- What TCP input does with it:
  - An established connection takes it whole when it starts at `receive_next` (which only the network worker moves): one lookup, one pass over the acknowledgement, the timestamps (they are the same in each segment) and the window, with the last segment's sequence number for the window update, as the segments one by one would have left it.
  - The payloads go into the receive queue in order, one packet each, as before (each through `socket_enqueue_stream_advance`, which takes the socket lock for each). One the queue refuses ends it: those after it are refused too, as they would leave a gap, and the acknowledgement goes at once.
  - It adds N to `ack_owed` (so the acknowledgement every `TCP_ACK_SEGMENTS` goes at the end of the packet that reaches the count), to `segments_in` and `acks_in`, and to Accurate ECN's packet count and CE count; `gro_merges` counts the N - 1 segments merged onto a head.
  - Anything else (a listener, a handshake, a closing connection, data out of order, repeated or overlapping, and every segment in a kernel built with `CONFIG_TCP_TEST_LOSS`) is taken apart and goes segment by segment, its headers put back, so reordering, trimming, D-SACK, the duplicate acknowledgements and PAWS see each segment as it came.
  - Fewer acknowledgements go than one by one would send: one for a merged packet that reaches `TCP_ACK_SEGMENTS` or two CE marks, where one by one would have sent one for every such count within it. Linux's GRO acknowledges the same way.
- LRO. Hardware LRO is not used: the Realtek controllers have none, and it merges what these rules refuse.

**Interfaces the steps added.**
- `net.tcpstats` version 4, one bump for all the new counts, each part behind a `TCP_STATS_HAVE_*` bit:
  - ECN: the state agreed, CE received, marks reported, CWR sent, window cuts;
  - SYN cookies: sent, accepted, refused;
  - Fast Open: cookies sent, data accepted, fallbacks;
  - offloads: TSO frames, GRO merges;
  - BBR: bandwidth, minimum round trip, state;
  - and `TCP_STATS_CC_BBR`.
- User-visible names:
  - `net.tcp.ecn` (11), `net.tcp.syncookies` (12) and `net.tcp.fastopen` (13);
  - `TCP_FASTOPEN` and its argument;
  - `"bbr"`;
  - the AccECN fields of `struct tcp_info`, filled under FreeBSD's names;
  - the congestion names in `sysctl.h`, sysctl(7) and sysctl(8).
- `net-device.h` (step 9):
  - TSO4 and TSO6 capability bits with their limits;
  - an IPv6 transmit checksum capability;
  - a scatter-gather capability;
  - a TSO-with-ECN capability.
- `packet-buf.h` (step 9):
  - the received ECN field (2 bits);
  - `gro_segs`;
  - the fragment array, `gso_size` and `PACKET_BUF_TX_TSO`, with the changed meaning of free, copy and physical for such packets;
  - the sender's completion `tx_done`, `tx_owner` and `tx_bytes`, and `packet_buf_tx_done` (TCP Small Queues).
- `net-device.h`, for TCP Small Queues (step 9): `NET_DEVICE_CAP_TX_DONE` and `net_device_tx_done`.
- No HAL change is needed: DMA goes through the generic DMA interface, not `hal.h`.

**Tests.**
- QEMU's user network terminates TCP and marks nothing. ECN is therefore checked between two sockets of the same kernel, with the test hook (`CONFIG_TCP_TEST_LOSS`) given a pattern that marks CE at IP input. That way the IP-layer recording and IPv6 reassembly are exercised, and the hook can drop an ECN SYN to test the fallback.
- SYN cookies are checked with `net.tcp.syncookies` set to 2: a forged and an expired cookie ACK, and cookies with and without timestamps (options restored or not offered).
- Fast Open is checked with a wrong cookie and a resent SYN.
- GRO's merge rules are checked on the host (ethernet and IPv4 input built as the kernel builds them, fed frames from a queue of the test's own): the merged layout and lengths, a final PSH, each refusal (a gap, a repeat, a pure acknowledgement, mixed CE, another acknowledgement, window, timestamp, device, flow, FIN, SACK, padding, the loopback), corrupt checksums and both limits. TCP's handling of a merged packet is checked on a machine receiving bulk data (`gro_merges` above 0, the data intact).
- The completion's run-once rule (`packet_buf_tx_done`, the last free, a reference held, copies) is checked on the host (`tsq-host`).
- TCP Small Queues' limit, the bound by the device (set, grown, grown out, the floor, not doubled for resends) and holding are checked on the host with the functions taken from `tcp.c` (`tsq-limit-host`). The test also runs a model of a 255-frame ring at 1 Gbit/s, with and without the bound.
- The congestion window's validation (full, the window of data, the growth rule, Reno and CUBIC, BBR left alone) is checked on the host with the functions taken from `tcp.c` (`cwnd-validate-host`). A model of a writer that keeps the ring full while the device holds 250 segments stops slow start at 500 segments; one the window alone limits grows two segments an acknowledgement.
- TSO, BBR, TCP Small Queues and the speeds are checked on real machines only.

### 1.4 IPv4 and IPv6 Fragments

Reassembly is one core,
[`reassembly.c`](../../src/kern/net/reassembly.c), shared by
[`ipv4-frag.c`](../../src/kern/net/ipv4-frag.c) (RFC 791, RFC 1122) and
[`ipv6-frag.c`](../../src/kern/net/ipv6-frag.c) (RFC 8200, RFC 5722).  A
family checks its header, builds the key (the device, the family, the source,
the destination, the identification and, for IPv4, the protocol) and hands
over the fragment's data.  The core keeps the pieces, bounds them, drops
overlaps and builds the whole packet; the family writes the header's lengths
and checksum and sends the ICMP error.  The network worker runs its timer.

- **Overlaps** drop the whole datagram; a piece equal in place, length and
  bytes to one already kept is dropped alone.  The rest of a dropped
  datagram's fragments are thrown away: for IPv6 until its deadline, for IPv4
  for 1 second only, as its 16-bit identifications come round again soon
  (RFC 4963).
- **Timeouts**, from the first fragment: 30 seconds for IPv4, 60 for IPv6.
  A datagram that runs out with its offset-zero fragment kept is answered
  with an ICMP Time Exceeded (IPv4 type 11 code 1), at most ten a second.
- **TCP** is put together only up to a 1984-byte IP packet.
- **ECN** is combined as RFC 3168 section 5.3 says.

The bounds (`reassembly.h`):

| Bound | 64-bit | 32-bit |
| --- | --- | --- |
| Datagrams waited for, in all / per source | 64 / 32 | 2 / 2 |
| Fragments of one datagram | 64 | 4 |
| Fragments kept, in all / per source | 1024 / 512 | 4 / 4 |
| Of which in jumbo packets | 12 | 0 |
| Reassembled IP packet | 65535 bytes | 1984 bytes |

A source is a family and a source address.  A source at its own bound gives up
its own oldest dropped datagram, else its oldest one, however young.  At the
bound on all, the oldest dropped datagram goes, else the oldest one at least a
second old, else the source's own oldest, else the arriving fragment is
dropped.

**Sending.**  An IPv4 datagram larger than the MTU of the device it leaves by
is cut into fragments, unless it is TCP's: only TCP carries DF, and TCP cuts
its segments to the path itself.  The identifications of the datagrams with DF
and of the others are counted apart.  UDP does not learn the path MTU; a
router on the way may cut its fragments further.  A datagram must also fit
one packet.  IPv6 output fragments UDP datagrams and ICMPv6 echo
requests/replies larger than the path MTU using RFC 8200 fragment headers
(with unpredictable per-destination identifications per RFC 7739, and up to
64 held packets per neighbor / 256 total in `nd6.c`), while TCP, MLD,
neighbor discovery, and ICMPv6 errors are never fragmented; datagrams
fitting the path MTU carry no fragment header.

**The size of a datagram.**  On the 64-bit machines a jumbo packet's storage
holds a 65535-byte IP datagram with its headroom (`packet-buf.h`); one frame,
a 9000-byte one too, keeps to `PACKET_BUF_FRAME_STORAGE_SIZE`, which bounds
the frames of a device, TCP's segments and the gathering of a stream's receive
queue.  A UDP socket takes up to 65535 bytes there (IPv4 carries 65507 of
data), an AF_UNIX datagram a standard packet, and the other families one
frame.  The 32-bit machines keep to the standard packet.  A datagram socket
keeps at most eight jumbo packets queued (`SOCKET_RECEIVE_JUMBO_MAX`), and
all the sockets that are not streams together no more than the jumbo packets
the pool got less the eight kept for the drivers' receive; a datagram past
either bound is dropped.

Limits of sending:

- ARP holds four packets for a next hop it is resolving, so a send that does
  not wait (`MSG_DONTWAIT`) loses the first datagram of five or more fragments
  to an unresolved next hop.  A send that waits resolves the next hop first.
- A device with a short transmit queue (USB CDC-ECM holds eight frames) may
  refuse a datagram of more fragments than it holds with `ENOBUFS`.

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
  driver to start it again (the Intel Wi-Fi driver restarts its firmware
  after a failure). After that `networkd` takes the radio down and up, as Wi-Fi off and
  on does. The cycles are 10 seconds apart at first, and the gap doubles up
  to 5 minutes.
  After a firmware failure the driver's recovery stops the device first, sends
  no command to the failed firmware, and only then reports the lost link; the
  association itself is made again by `networkd`. This holds for the older
  two-image devices (the Intel 8265) as for the newer ones: a failure found
  while the driver waits for a command's answer starts the same recovery, and
  a device stop whose DMA does not report idle in time still succeeds once the
  reset has halted it. The restarted firmware keeps nothing of the earlier
  scan, so the WLAN layer forgets its scan results when the driver gives it
  the new epoch's scan profile, and the next join waits for a new scan.
  The automatic attempts for a saved network are paced by
  [`wifi-backoff.c`](../../userland/base/networkd/wifi-backoff.c). The wait
  between attempts starts at 5 seconds. When a wave fails because the Wi-Fi
  device itself failed (`EIO`, `ENXIO` or `ENODEV` for any of its candidates),
  the wait doubles up to 300 seconds, so a device that fails on every join is
  not driven in a tight loop. A refused key (`EACCES`), a network out of
  reach and a join that timed out do not lengthen it, because the device
  worked. The time before which no attempt may start is kept as well, so that
  a routing-socket event cannot start one earlier. A success, a change of the
  saved profiles, or an explicit Wi-Fi request (on, off, connect,
  disconnect) puts the wait back to 5 seconds and clears that time. Each failed
  wave logs one line with the error and the next wait, and a Wi-Fi request
  that turns Wi-Fi on, off or disconnects logs one line with the user's id. A
  failed join says which of two states `networkd` is left in: paused until
  the next Wi-Fi request (the user disconnected), or not paused.
  Across a daemon restart or crash recovery, `networkd` preserves its non-secret
  Wi-Fi policy intent (`enabled`, owner UID, whether automatic joining is
  `paused` because the user left Wi-Fi enabled and unconnected, and open login
  session UIDs) in `/run/networkd/wifi-state` (0600, owned by root, updated
  atomically via rename on enable, disable, manual disconnect, manual join
  success or failure, owner transfer, and session open/close, and never
  overwritten during shutdown teardown). After signaling `READY`, startup reads
  this record and restores only session UIDs that still match an active `seat0`
  `USER_PROCESS` entry in `utmpx`. If the recorded non-root owner appeared in
  the recorded sessions and is no longer active on `seat0`, restore falls back
  to UID 0 (root) and clears `paused`, matching live logout behavior; an owner
  not listed in the recorded sessions keeps ownership. When `enabled` is 1 and
  `/var/db/wifi-off` is absent, startup re-enables Wi-Fi for that owner; if
  `paused` remains set, it places the enabled policy in `manual-disconnected`
  without scheduling automatic search (while still preparing the radios) and
  logs `networkd: Wi-Fi policy restored for uid N after a restart; automatic joining stays paused`
  (otherwise `networkd: Wi-Fi policy restored for uid N after a restart`).
  Because `/run` is empty after a reboot, cold-boot behavior is unchanged.
- **Saved Keys**:
  A key typed for a network is not kept before it is known to work.
  The compositor stages it first (saved with the automatic join off, keeping
  what the profile held before), then joins. If the join works, the profile is
  committed (automatic join on). If it fails, the profile is rolled back: a
  profile that did not exist is deleted, and an earlier one gets its old key and
  mode back, so a key the network refused never stays in the store, and a
  join that failed for another reason never turns on the automatic join. A
  failure after the stage, before the join is answered (the daemon cannot be
  told, or the join cannot be sent), rolls back the same way. The store
  (`wifi-store.c`) does each of stage, commit and rollback as a locked,
  atomic rewrite of the file; the stage itself is two such steps (reading the
  profile it replaces, then writing the new one), so it is not one atomic
  change. A store that cannot be written is answered
  `KL_SYSTEM_RESULT_NOT_SAVED`, which the client shows as "could not be saved"
  and not as a failed join; a key refused for its form stays `EINVAL`. The
  rollback is also tried on the compositor's own thread when no memory is left
  for its job, but a compositor that ends between the join's answer and the
  end of the rollback leaves the staged profile (manual, so it is not joined
  by itself) in the store until the next save of that network. Where the OS
  store cannot give a key back (the wpa_supplicant backends of Linux and
  FreeBSD), a rollback removes the profile, and the earlier key is not
  restored.
- **Refused Keys**:
  When a network refuses the saved key of a network that was joined without a
  new key (`EACCES` during the association), the saved key is removed from
  the store it came from, however often it worked before, and the person is
  asked for the key again. For a join from Settings or the system indicator's
  Wi-Fi page the compositor removes it (through the rollback of a network that was not saved,
  then tells `networkd` the saved networks changed, as `PROFILES_CHANGED`),
  and the client opens its key field and says that the saved key was removed.
  For an automatic attempt `networkd` removes it from the store of the
  account the profile came from, in addition to setting it aside until its
  store changes, and logs one line. A failure of the device (`EIO`,
  `ETIMEDOUT`) says nothing of the key: it is kept, the failure is shown as
  "the Wi-Fi device failed while joining, the key was not checked and no key
  was saved", and `networkd` slows its attempts down as above.
- **Diagnostics**:
  Every line of the daemon, and every line that `dhcpc` writes when the daemon
  runs it, goes to syslog (`/var/log/messages`) and none to the console, where
  it would run into the login prompt. The console has only what `init` says of
  the service: that it started, or why it did not. A client whose credentials
  cannot be read is logged; the admitted ones are not.
- **Dynamic DNS Resolver**:
  Consolidates name servers and domain search lists from DHCPv4 (option 6, and
  option 119 or option 15 when 119 is absent), IPv6 Router Advertisements
  (RDNSS and DNSSL), and DHCPv6 (options 23 and 24), ordering DHCPv4 entries
  ahead of IPv6 entries and atomically publishing the result to
  `/etc/resolv.conf`.  Every dynamic writer uses the shared merge rule
  ([`resolvconf.c`](../../userland/base/net/resolvconf.c)): it replaces only its
  own prior entries, keeps unrelated lines and other sources' entries intact,
  writes at most three name servers, six search domains, and a 256-byte
  `search` line, uses the first comment line (`# Generated by dhcpc for <if>`)
  to identify which interface's DHCPv4 lease owns the leading entries, and
  withdraws its own entries when a lease ends or is forgotten.  A wired or
  Wi-Fi lease that ends (a disconnect, a cable out past its grace, net down, a
  device removed) takes its own name servers and search domains out at once:
  the first line is then `# Generated by dhcpc`, and a file with nothing else
  left is removed.  A file whose first line names another interface or
  networkd is left alone.  Name servers named by hand (`net.conf`'s,
  `net dns`, `net lan set --dns`) replace `/etc/resolv.conf` whole and stay
  alone in it: `networkd` keeps them in memory (read from `net.conf` when it
  starts), runs `dhcpc` with `-n` so that no lease writes the file, and adds
  nothing of the advertisements or DHCPv6, until others or none are named.
  With `mode: merge` the networks' entries join them.  A root file system that
  refuses the write (read-only, or full) does
  not undo the lease: `dhcpc` keeps the address and the default route, says on
  its standard error that `/etc/resolv.conf` could not be written, and exits 0;
  `networkd` logs that line as a warning (`networkd: <interface>: DHCP: ...`)
  in `/var/log/messages`.  Name resolution then uses whatever the file already
  holds.
  For DHCPv6, `networkd` runs `dhcpc -6` with `-n`, reads the name servers and
  search domains from the record `dhcpc` leaves, and puts them in after those of
  the Router Advertisements; so they go when the link goes down, and come back
  when another writer drops them.  The entries `networkd` adds for IPv6 are
  named in the file itself by comment lines (`# networkd dns SERVER`,
  `# networkd search DOMAIN...`), which the other writers keep; a `networkd`
  that starts, after a restart or a boot, takes out the ones named there, and
  puts in those of the next advertisement.  `dhcpc -6` run by hand writes the file
  itself.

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

What a wired lease carries is recorded when the lease is obtained: the
default route `dhcpc` put in (or built from the lease's router) and the name
servers and search list of the lease `dhcpc` recorded for the interface.  When
the preferred interface changes, `networkd` merges that interface's name
servers and search list ahead of other sources in `/etc/resolv.conf`,
replacing the previous DHCPv4 entries while preserving IPv6 servers, IPv6 search
domains, and other lines, so that an interface taking over the default brings
its own router and resolver settings with it.  The same is kept in memory for
the Wi-Fi connection's lease, for `dhcpc`'s record may be gone by the time the
connection ends.

The lease `dhcpc` records is kept in two places: `/run/dhcpc/<interface>.dhcp4`
(the memory-backed `/run`, written whatever state the root file system is in,
and read first) and `/var/db/dhcpc/<interface>.dhcp4` (written as far as that
file system lets it, and the one that survives a restart).  `networkd` times
a lease's renewal and expiry from this record, so a root that refuses writes
does not leave a lease unrefreshed.  Forgetting a lease removes both copies.
A record is written only in a directory that is the writer's own and that no
one else may write, never through a link in its place.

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
