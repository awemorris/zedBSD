# TCP and IPv4 interfaces

Status: specification

This page describes the TCP of zedBSD as a program and an administrator see
it: the socket options, the `TCP_INFO` structure, the system variables that
switch TCP's features, the per-connection statistics of `net.tcpstats`, the
offloads and the boot parameters that turn them on, and the limits. The design
behind them (how loss is detected and recovered, congestion control, the
order the parts were added in) is in
[the networking architecture, section 1.3](../architecture/networking.md#13-tcp).

The headers are authoritative:
[`include/uapi/netinet.h`](../../include/uapi/netinet.h) for the socket
options, [`include/uapi/tcp-info.h`](../../include/uapi/tcp-info.h) for
`struct tcp_info` and [`include/uapi/sysctl.h`](../../include/uapi/sysctl.h)
for the system variables and `net.tcpstats`.

## 1. Socket options

| Option | Level | Value | Type | Default | Meaning |
| --- | --- | --- | --- | --- | --- |
| `TCP_NODELAY` | `IPPROTO_TCP` | 1 | int | 0 (off) | Nonzero turns Nagle's algorithm off: no short segment is held back, and one held now goes at once. Get and set. |
| `TCP_MAXSEG` | `IPPROTO_TCP` | 2 | int | None (reads 536 before the connection has a size) | Caps the segment size: the MSS this end's SYN offers when set before the connection opens, and the payload of the segments sent from then on (less the 12 bytes of the timestamps option when the connection uses it). It never raises them. A value below `TCP_MAXSEG_MIN` (88) or above 65535 fails with `EINVAL`. Reading gives the size the connection sends now, or the cap set, or else 536. |
| `TCP_INFO` | `IPPROTO_TCP` | 32 | `struct tcp_info` | — | The state of the connection, in FreeBSD's layout (section 2). Get only: a set fails with `EINVAL`. A buffer shorter than the structure gets its first bytes. |
| `TCP_CONGESTION` | `IPPROTO_TCP` | 64 | string, at most `TCP_CA_NAME_MAX` (16) bytes with the NUL | The value of `net.tcp.congestion` when the socket was made (`cubic` unless changed) | Names the connection's congestion control: `reno`, `cubic` or `bbr`. An unknown name fails with `ESRCH`. Set at once in any state; the window and threshold stay and the new control's own measures start afresh. A connection that `accept(2)` returns takes its listener's control only when the listener set one with this option; otherwise it takes `net.tcp.congestion` as it is when the SYN comes, as Linux does. |
| `TCP_KEEPIDLE` | `IPPROTO_TCP` | 256 | int, seconds | 7200 | The silence before the first keepalive probe, for a socket with `SO_KEEPALIVE`. From 1 to `TCP_KEEP_MAX` (2147483); another value fails with `EINVAL`. A new socket starts from these system values, and an accepted connection takes its listener's. |
| `TCP_KEEPINTVL` | `IPPROTO_TCP` | 512 | int, seconds | 75 | The time between keepalive probes. Same range as `TCP_KEEPIDLE`. |
| `TCP_KEEPCNT` | `IPPROTO_TCP` | 1024 | int | 9 | The probes that may go unanswered before the connection is dropped. Same range as `TCP_KEEPIDLE`. |
| `TCP_FASTOPEN` | `IPPROTO_TCP` | 1025 | int or `struct tcp_fastopen` | 0 (off) | Turns TCP Fast Open (RFC 7413) on or off for the socket, in FreeBSD's form. On a listener (set before `listen(2)`), a SYN with a valid cookie has its data taken and its connection given to `accept(2)` before the handshake ends. On a client, `connect(2)` only asks the server for a cookie and sends no data; `sendto(2)` with the server's address connects and puts its first bytes in the SYN once a cookie for the server is cached (a cache of 16 servers). The `psk` of `struct tcp_fastopen` is a key shared with the server; the SYN then carries SipHash-2-4 of the cookie under it. Setting it fails with `EPERM` while `net.tcp.fastopen` allows neither side (a listener needs the server bit), and with `EINVAL` on a socket past connecting. Reading gives 1 when it is on, and on an accepted connection when the SYN carried the option. |
| `TCP_MAXUNACKTIME` | `IPPROTO_TCP` | 68 | int, seconds | 0 (never) | Drops the connection with a reset when sent data has made no progress for this long. A negative value fails with `EINVAL`. |

A socket option that `setsockopt(2)` or `getsockopt(2)` gets at a level other
than `IPPROTO_TCP`, or on a socket that is not a TCP socket, fails with
`ENOPROTOOPT`. A value of the wrong size fails with `EINVAL`. The options are
declared in [`include/uapi/netinet.h`](../../include/uapi/netinet.h).

`TCP_FASTOPEN` follows FreeBSD, not Linux. On a client, `connect(2)` followed
by a write does not put data in the SYN; only `sendto(2)` with an address does.
Data in a SYN may reach the server twice, so a program opts in for each
socket, and `net.tcp.fastopen` (section 3) must allow its side first.

## 2. TCP_INFO

`struct tcp_info`, in [`include/uapi/tcp-info.h`](../../include/uapi/tcp-info.h),
has the order, the types and the units of FreeBSD 15.0-RELEASE's, so that a
program written for FreeBSD's `TCP_INFO` reads it as it is. It is 256 bytes on
32-bit and 64-bit programs alike. A field whose name begins with two
underscores is one FreeBSD keeps reserved; it is 0 here too, except the six
`__tcpi_*_bytes` fields of Accurate ECN, which this system fills. Times are in
microseconds, sizes and windows in bytes. Of the 56 fields, 35 are filled and
21 stay 0 (the reserved fields, `tcpi_snd_bwnd`, `tcpi_toe_tid` and the
padding); their rows end with "Always 0".

| Field | Type | Unit | Meaning in this system |
| --- | --- | --- | --- |
| `tcpi_state` | uint8_t | `TCPS_*` | The connection's state, numbered as FreeBSD's `TCPS_*` (0 closed, 1 listen, 2 SYN sent, 3 SYN received, 4 established, 5 close wait, 6 FIN wait 1, 7 closing, 8 last ACK, 9 FIN wait 2, 10 time wait). These are not the numbers `net.tcpstats` uses. |
| `__tcpi_ca_state` | uint8_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_retransmits` | uint8_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_probes` | uint8_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_backoff` | uint8_t | — | FreeBSD's reserved field. Always 0. |
| `tcpi_options` | uint8_t | `TCPI_OPT_*` bits | What both ends agreed: `TCPI_OPT_TIMESTAMPS` 0x01, `TCPI_OPT_SACK` 0x02, `TCPI_OPT_WSCALE` 0x04, `TCPI_OPT_ECN` 0x08 (classic or Accurate ECN), `TCPI_OPT_TOE` 0x10 (never set), `TCPI_OPT_TFO` 0x20 (Fast Open is on for the socket), `TCPI_OPT_ACE` 0x40 (Accurate ECN). |
| `tcpi_snd_wscale` | uint8_t, 4 bits | shift | The shift of the windows the peer advertises; 0 without window scaling. |
| `tcpi_rcv_wscale` | uint8_t, 4 bits | shift | The shift of this end's windows; 0 without window scaling. |
| `tcpi_rto` | uint32_t | microseconds | The retransmission timeout as it stands, doubled by the timeouts since the last round-trip sample. |
| `__tcpi_ato` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `tcpi_snd_mss` | uint32_t | bytes | The payload of a segment sent now. |
| `tcpi_rcv_mss` | uint32_t | bytes | The segment size this end's SYN offered (1460 over IPv4, 1440 over IPv6 when it has none yet). |
| `__tcpi_unacked` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_sacked` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_lost` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_retrans` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_fackets` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_last_data_sent` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_last_ack_sent` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `tcpi_last_data_recv` | uint32_t | microseconds | The time since payload last arrived; 0 before any has. |
| `__tcpi_last_ack_recv` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_pmtu` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_rcv_ssthresh` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `tcpi_rtt` | uint32_t | microseconds | RFC 6298's smoothed round-trip time; 0 before the first sample. |
| `tcpi_rttvar` | uint32_t | microseconds | RFC 6298's round-trip variation; 0 before the first sample. |
| `tcpi_snd_ssthresh` | uint32_t | bytes | The slow start threshold. |
| `tcpi_snd_cwnd` | uint32_t | bytes | The congestion window. |
| `__tcpi_advmss` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_reordering` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `__tcpi_rcv_rtt` | uint32_t | — | FreeBSD's reserved field. Always 0. |
| `tcpi_rcv_space` | uint32_t | bytes | The window this end advertised last. |
| `tcpi_snd_wnd` | uint32_t | bytes | The window the peer advertised last. |
| `tcpi_snd_bwnd` | uint32_t | — | FreeBSD's field for the bandwidth-delay window. Always 0. |
| `tcpi_snd_nxt` | uint32_t | sequence number | The next byte to be sent. |
| `tcpi_rcv_nxt` | uint32_t | sequence number | The next byte expected. |
| `tcpi_toe_tid` | uint32_t | — | The TCP offload engine's identifier. This system has no such engine. Always 0. |
| `tcpi_snd_rexmitpack` | uint32_t | segments | Segments resent since the connection was made. |
| `tcpi_rcv_ooopack` | uint32_t | segments | Segments received out of order. |
| `tcpi_snd_zerowin` | uint32_t | count | Zero windows this end sent. |
| `tcpi_delivered_ce` | uint32_t | packets | The packets the peer reported marked Congestion Experienced: by its Accurate ECN counter, or under classic ECN by the acknowledgements with ECE this end acted on, one a round trip. |
| `tcpi_received_ce` | uint32_t | packets | The packets received marked Congestion Experienced. |
| `__tcpi_delivered_e1_bytes` | uint32_t | bytes | Under Accurate ECN, the payload bytes the peer's option reported received with ECT(1); wraps at 2^32. FreeBSD names it as a reserved field; here it is filled. |
| `__tcpi_delivered_e0_bytes` | uint32_t | bytes | As above, with ECT(0). |
| `__tcpi_delivered_ce_bytes` | uint32_t | bytes | As above, with CE. |
| `__tcpi_received_e1_bytes` | uint32_t | bytes | Under Accurate ECN, the payload bytes this end received with ECT(1); wraps at 2^32. |
| `__tcpi_received_e0_bytes` | uint32_t | bytes | As above, with ECT(0). |
| `__tcpi_received_ce_bytes` | uint32_t | bytes | As above, with CE. |
| `tcpi_total_tlp` | uint32_t | count | Tail loss probes sent. |
| `tcpi_total_tlp_bytes` | uint64_t | bytes | The bytes of those probes. |
| `tcpi_snd_una` | uint32_t | sequence number | The oldest byte sent and not acknowledged. |
| `tcpi_snd_max` | uint32_t | sequence number | The most ever sent. |
| `tcpi_rcv_numsacks` | uint32_t | blocks | The blocks of data held past a gap that this end's SACK option reports. |
| `tcpi_rcv_adv` | uint32_t | sequence number | The right edge of the window this end advertised; 0 before one was. |
| `tcpi_dupacks` | uint32_t | count | The duplicate acknowledgements received in a row. With SACK, as RFC 6675 counts them (an acknowledgement that reports a segment newly SACKed). |
| `tcpi_rttmin` | uint32_t | microseconds | The least round trip of the last five minutes. |
| `__tcpi_pad` | uint32_t[14] | — | Padding to 256 bytes (the structure's size is the same on 32-bit and 64-bit programs). Always 0. |

A connection that has not reached a state a field describes leaves the field 0;
for example `tcpi_rtt` is 0 until the first round-trip sample.

## 3. System variables

The run-time switches of TCP are system variables; their types, defaults,
values and manual pages are in
[the net rows of the list of system variables](sysctl.md#net).

When a change takes effect:

| Variable | A change affects |
| --- | --- |
| `net.tcp.congestion` | Sockets made afterwards. A socket that exists keeps its own; `TCP_CONGESTION` changes one socket. |
| `net.tcp.rack`, `net.tcp.frto`, `net.tcp.slow_start_after_idle`, `net.tcp.pacing`, `net.tcp.hystart`, `net.tcp.pmtud`, `net.tcp.pmtud_blackhole` | Every connection, open ones included, from its next decision on. |
| `net.tcp.timestamps` | New connections. A connection already open keeps what its handshake chose. |
| `net.tcp.ecn` | Connections opened from then on. An open one keeps what its handshake agreed. |
| `net.tcp.syncookies` | The next SYN a listener answers. |
| `net.tcp.fastopen` | The next `setsockopt(TCP_FASTOPEN)` and the next SYN: a socket that already set the option stays on, but a client sends data in its SYN only while the client bit is set, and a listener takes it only while the server bit is set. |

Only the superuser may write them (`EPERM` otherwise), and a value outside the
range in the list is refused with `EINVAL` and changes nothing. The same names
are in [`sysctl(7)`](../../userland/base/man/man7/sysctl.7).

## 4. Statistics (net.tcpstats)

`net.tcpstats` gives the state of every TCP socket and what it has done since
it was created. A read returns a header (`struct tcp_stats_header`) followed by
`count` entries (`struct tcp_stats_entry`), both in
[`include/uapi/sysctl.h`](../../include/uapi/sysctl.h). The current version is
`TCP_STATS_VERSION`, 5. A later version only appends fields to the end of an
entry; it does not move or resize the ones before. A reader therefore checks
`version`, and takes the sizes from the header: `struct_size` for the header
and `element_size` for each entry. A reader of an older version reads the
fields it knows at the start of each entry and steps by `element_size`; a
reader of a newer version than the kernel finds the fields it does not know
beyond `element_size` and treats them as not kept. Within an entry, the
`features` bits say which groups of fields are kept; a field of a group whose
bit is clear is 0 and means "not kept", not "zero". All fields have fixed
widths, so one layout serves 32-bit and 64-bit programs. Reading takes no
privilege, but the three sequence numbers are given to the superuser only.

The version a field first appears in is in the "Since version" column.
Version 2 added the congestion control's fields, version 3 the loss recovery
counts, version 4 the ECN, SYN cookie, Fast Open, offload and BBR fields, and
version 5 what the devices hold of the connection.

### 4.1 Header

| Field | Since version | Meaning |
| --- | --- | --- |
| `version` | 1 | `TCP_STATS_VERSION`, 5: the layout of the entries. |
| `struct_size` | 1 | The size of this header in bytes (72). |
| `element_size` | 1 | The size of one entry in bytes (552 in version 5). |
| `count` | 1 | The number of entries that follow. |
| `packets_total` | 1 | The standard packets of the network stack's pool. |
| `packets_used` | 1 | How many of them are taken now. |
| `packets_used_max` | 1 | The most that were ever taken. |
| `packet_alloc_failures` | 1 | The allocations that found no standard packet free to them. |
| `time_ms` | 1 | The time of the reading, in milliseconds since boot. |
| `jumbo_total` | 1 | The pool's jumbo packets (0 where the machine has none). |
| `jumbo_used` | 1 | How many jumbo packets are taken now. |
| `jumbo_used_max` | 1 | The most jumbo packets ever taken. |
| `jumbo_reserve` | 1 | How many jumbo packets are kept for the drivers' receive. |
| `jumbo_alloc_failures` | 1 | The jumbo allocations outside that reserve that found none free. |

### 4.2 Entry

| Field | Since version | Meaning |
| --- | --- | --- |
| `family` | 1 | `TCP_STATS_FAMILY_INET` (4) or `TCP_STATS_FAMILY_INET6` (6): whether the addresses are IPv4 (4 bytes) or IPv6 (16). |
| `state` | 1 | The connection's state: 0 closed, 1 listen, 2 SYN sent, 3 SYN received, 4 established, 5 FIN wait 1, 6 FIN wait 2, 7 close wait, 8 last ACK, 9 time wait, 10 closing. This is not the numbering of `tcpi_state`. |
| `features` | 1 | The `TCP_STATS_HAVE_*` bits of the fields this entry keeps (section 4.3). |
| `backoff` | 1 | How many times the retransmission timeout is doubled. |
| `local_address` | 1 | The local address, 16 bytes; an IPv4 address is in the first 4, in network order. |
| `remote_address` | 1 | The remote address, in the same form. |
| `local_port` | 1 | The local port. |
| `remote_port` | 1 | The remote port. |
| `rtt_samples` | 1 | How many round-trip samples `srtt_us` and `rttvar_us` come from; while it is 0 they mean nothing. |
| `send_unacknowledged` | 1 | The oldest byte sent and not acknowledged. Given to the superuser only (`TCP_STATS_HAVE_SEQUENCE`); 0 for another reader. |
| `send_next` | 1 | The end of what was handed to the device. Superuser only. |
| `send_window` | 1 | The window the peer last advertised. |
| `receive_next` | 1 | The next byte expected. Superuser only. |
| `receive_window` | 1 | The window this end last put in a segment. |
| `in_flight_bytes` | 1 | The sequence space sent and not acknowledged. |
| `send_segments` | 1 | The segments in the send ring, unsent ones included. |
| `send_ring` | 1 | The size of the send ring in segments. |
| `send_mss` | 1 | The payload of a segment sent now. |
| `receive_mss` | 1 | The segment size this end offered. |
| `reorder_segments` | 1 | The segments kept ahead of a gap. |
| `receive_packets` | 1 | The packets waiting for the reader. |
| `receive_bytes` | 1 | The bytes waiting for the reader. |
| `receive_limit_bytes` | 1 | The receive queue's limit in bytes. |
| `cwnd` | 1 | The congestion window (`TCP_STATS_HAVE_CWND`). |
| `ssthresh` | 1 | The slow start threshold. |
| `srtt_us` | 1 | RFC 6298's smoothed round trip, in microseconds (`TCP_STATS_HAVE_RTT`). |
| `rttvar_us` | 1 | RFC 6298's round-trip variation, in microseconds. |
| `rto_ms` | 1 | The retransmission timeout it waits now (doubled by `backoff`), in milliseconds. |
| `retransmit_in_ms` | 1 | How long is left of it; 0 when no segment is outstanding. |
| `segments_out` | 1 | Segments sent, of every kind. |
| `segments_in` | 1 | Segments received. |
| `data_segments_out` | 1 | Data segments queued for their first transmission. |
| `data_bytes_out` | 1 | Their bytes. |
| `data_bytes_in` | 1 | Payload bytes taken in order. |
| `retransmit_segments` | 1 | Segments resent by the retransmission path that the device took. |
| `retransmit_bytes` | 1 | Their bytes. |
| `immediate_resends` | 1 | Resends made at once rather than at the timeout: the timer's immediate resends of the oldest segment (a reopened window, a FIN alone found lost, and without SACK a fast retransmit or a partial acknowledgement), counted when scheduled; and with SACK the resends of a recovery's holes, counted when the device takes them. |
| `send_refused` | 1 | The times the device or the packet pool refused a segment, which then waited in the ring to be sent again. |
| `send_buffer_sleeps` | 1 | The times a writer found no packet for a segment's copy and slept before it tried again. |
| `segment_send_failures` | 1 | Segments the stack failed to hand to the device (an acknowledgement or a resend lost on the way out). |
| `acks_in` | 1 | Acknowledgements received. |
| `duplicate_acks_in` | 1 | Acknowledgements that acknowledged nothing new while data was outstanding. |
| `acks_outside` | 1 | Acknowledgements ignored as outside the outstanding sequence space. |
| `zero_windows_in` | 1 | Zero windows received. |
| `zero_windows_out` | 1 | Zero windows sent. |
| `window_updates_out` | 1 | Window updates sent by a read. |
| `old_segments_in` | 1 | Segments wholly before `receive_next`. |
| `out_of_order_in` | 1 | Segments ahead of `receive_next`. |
| `out_of_order_kept` | 1 | Of those, the ones kept. |
| `receive_refused` | 1 | In-order segments the receive queue had no room for. |
| `fast_retransmits` | 1 | Fast retransmissions (`TCP_STATS_HAVE_FAST_RETRANSMIT`). |
| `cc` | 2 | The congestion control: `TCP_STATS_CC_RENO` 0, `TCP_STATS_CC_CUBIC` 1, `TCP_STATS_CC_BBR` 2 (`TCP_STATS_HAVE_CC`). |
| `cubic_w_max_kb` | 2 | CUBIC's window before the last loss in KiB; 0 for Reno. |
| `cubic_k_ms` | 2 | CUBIC's K in milliseconds; 0 for Reno. |
| `cwnd_state` | 2 | The `TCP_STATS_CWND_*` bits (section 4.3). |
| `tlp_probes` | 3 | Tail loss probes sent (`TCP_STATS_HAVE_RECOVERY` covers this and the following counts through `pmtu_changes`). |
| `tlp_repairs` | 3 | Probes that repaired a loss. |
| `rack_lost` | 3 | Segments RACK marked lost. |
| `sack_recoveries` | 3 | Recoveries started by the SACK scoreboard or RACK rather than by three duplicate acknowledgements. |
| `undo_events` | 3 | Window cuts undone because the resends were needless. |
| `spurious_rtos` | 3 | Timeouts that F-RTO or the timestamps (Eifel) found spurious. |
| `dsacks_in` | 3 | D-SACK blocks received. |
| `hystart_exits` | 3 | Slow starts HyStart++ ended. |
| `pacing_waits` | 3 | Sends pacing held back. |
| `paws_drops` | 3 | Segments PAWS dropped. |
| `pmtu_changes` | 3 | Changes of the segment size for the path: an IPv6 Packet Too Big, an IPv4 fragmentation needed, or the black hole fallback. |
| `ecn_state` | 4 | What ECN the connection agreed: `TCP_STATS_ECN_NONE` 0, `TCP_STATS_ECN_CLASSIC` 1, `TCP_STATS_ECN_ACCURATE` 2 (`TCP_STATS_HAVE_ECN` covers this and `ce_in` to `ecn_cuts`). |
| `bbr_state` | 4 | BBR's state (section 4.3); meaningful with `TCP_STATS_HAVE_BBR`, which is set only for a connection under BBR. |
| `ce_in` | 4 | Packets received marked Congestion Experienced. |
| `ce_delivered` | 4 | Packets the peer reported marked, by acknowledgements with ECE under RFC 3168 or by the Accurate ECN counter. |
| `cwr_out` | 4 | Segments sent with CWR. |
| `ecn_cuts` | 4 | Window cuts for those reports, at most one a round trip. |
| `syncookies_sent` | 4 | On a listener, SYN cookies sent (`TCP_STATS_HAVE_SYNCOOKIES` covers the three counts). |
| `syncookies_accepted` | 4 | Cookies that came back valid and made a connection. |
| `syncookies_refused` | 4 | Cookies refused: forged, too old, or met a full accept queue. |
| `fastopen_cookies_sent` | 4 | Fast Open cookies sent (`TCP_STATS_HAVE_FASTOPEN` covers the three counts). |
| `fastopen_data_accepted` | 4 | SYNs whose data was taken. |
| `fastopen_fallbacks` | 4 | Fast Open attempts that fell back to a plain handshake. |
| `tso_frames` | 4 | Segmentation offload frames handed to a device; 0 while the offload is off (`TCP_STATS_HAVE_OFFLOAD` covers this and `gro_merges`). |
| `gro_merges` | 4 | Received segments merged onto another before TCP saw them; 0 while GRO is off. |
| `bbr_bandwidth` | 4 | BBR's estimate of the path's bandwidth, in bytes per second (`TCP_STATS_HAVE_BBR`). |
| `bbr_min_rtt_us` | 4 | The shortest round trip BBR keeps, in microseconds; 0 before the first sample. |
| `tsq_held` | 5 | The bytes the network devices hold of the connection (TCP Small Queues; `TCP_STATS_HAVE_TSQ` covers this and the two after it). |
| `tsq_ceiling` | 5 | The bound a device's refusal for a full queue set on `tsq_held`, as it has grown since; 0 when none. |
| `tsq_rate_shift` | 5 | The shift of the pacing rate that gives the share the connection may keep queued: 0 before a counted segment, 8 through a wireless device, 10 through any other. |

### 4.3 Values

The bits of `features`:

| Bit | Value | The entry keeps |
| --- | --- | --- |
| `TCP_STATS_HAVE_CWND` | 0x1 | `cwnd` |
| `TCP_STATS_HAVE_RTT` | 0x2 | `srtt_us`, `rttvar_us` |
| `TCP_STATS_HAVE_WSCALE` | 0x4 | window scaling |
| `TCP_STATS_HAVE_SACK` | 0x8 | SACK |
| `TCP_STATS_HAVE_FAST_RETRANSMIT` | 0x10 | `fast_retransmits` |
| `TCP_STATS_HAVE_SEQUENCE` | 0x20 | the sequence numbers: the reader is the superuser |
| `TCP_STATS_HAVE_CC` | 0x40 | `cc`, `cubic_w_max_kb`, `cubic_k_ms`, `cwnd_state` |
| `TCP_STATS_HAVE_RECOVERY` | 0x80 | `tlp_probes` to `pmtu_changes` |
| `TCP_STATS_HAVE_ECN` | 0x100 | `ecn_state`, `ce_in` to `ecn_cuts` |
| `TCP_STATS_HAVE_SYNCOOKIES` | 0x200 | `syncookies_sent` to `syncookies_refused` |
| `TCP_STATS_HAVE_FASTOPEN` | 0x400 | `fastopen_cookies_sent` to `fastopen_fallbacks` |
| `TCP_STATS_HAVE_OFFLOAD` | 0x800 | `tso_frames`, `gro_merges` |
| `TCP_STATS_HAVE_BBR` | 0x1000 | `bbr_state`, `bbr_bandwidth`, `bbr_min_rtt_us`: the entry's congestion control is BBR |
| `TCP_STATS_HAVE_TSQ` | 0x2000 | `tsq_held`, `tsq_ceiling`, `tsq_rate_shift` |

The values of `cc`: `TCP_STATS_CC_RENO` 0, `TCP_STATS_CC_CUBIC` 1,
`TCP_STATS_CC_BBR` 2.

The values of `ecn_state`: `TCP_STATS_ECN_NONE` 0, `TCP_STATS_ECN_CLASSIC` 1
(RFC 3168), `TCP_STATS_ECN_ACCURATE` 2 (RFC 9768).

The values of `bbr_state`, with the names of the BBR draft: `TCP_STATS_BBR_STARTUP` 0,
`TCP_STATS_BBR_DRAIN` 1, `TCP_STATS_BBR_PROBE_BW_DOWN` 2,
`TCP_STATS_BBR_PROBE_BW_CRUISE` 3, `TCP_STATS_BBR_PROBE_BW_REFILL` 4,
`TCP_STATS_BBR_PROBE_BW_UP` 5, `TCP_STATS_BBR_PROBE_RTT` 6.

The bits of `cwnd_state`: `TCP_STATS_CWND_BLOCKED` 0x1 (the sending in the
current window of data ended with the congestion window full, so the window
limits the sending), `TCP_STATS_CWND_EPOCH` 0x2 (a CUBIC epoch runs),
`TCP_STATS_CWND_AFTER_TIMEOUT` 0x4 (the next CUBIC epoch starts after a
timeout, with K = 0).

## 5. Offloads

TCP segmentation offload (TSO), generic receive offload (GRO) and TCP small
queues (TSQ) are built. TSO and GRO are off by default and TSQ is on by default.
Each is controlled by a token of the [kernel boot parameters](kernel-boot-parameters.md#12-network-and-tcp),
which lists every boot token of the network stack and its drivers in one
section.

| Offload | Token | Where it applies |
| --- | --- | --- |
| TCP segmentation offload (TSO) | `rtl8168.tso=on`, `intel-gbe.tso=on` | TCP over IPv4, through an RTL8168 controller (`re0` and on) and an Intel 82574L (`em0` and on). Not an I219 (its chipset's erratum, as Linux and FreeBSD treat it), not the RTL8125 family (no public source for its descriptors' large-send bits), not IPv6. |
| Generic receive offload (GRO) | `ipv4.gro=on` | TCP over IPv4, in the software IPv4 input of any interface. |
| TCP small queues (TSQ) | on by default; `tcp.tsq=off` turns it off (`tcp.tsq=on` is accepted and means the default) | Through a device that gives back every packet it accepted (`intel-gbe`, `rtl8168`, `usb-rtl815x`, and a wireless one that does). Through any other device nothing is counted or held. |

**TSO.** With the token, the driver tells TCP it can cut one large packet into
segments: an RTL8168 takes up to 64000 bytes and 64 fragments, and an 82574L up
to 65536 bytes (the Ethernet header included) and 38 fragments. TCP then hands
the device one packet of up to that size for several segments instead of one
packet each, and `tso_frames` counts those packets. A packet the device cannot
carry is refused with `EOPNOTSUPP` and TCP sends its segments one by one.
Resends, probes and the test loss hook never use it. IPv4 only. The tokens are
per driver because other systems disagree on whether these controllers'
large send is sound (FreeBSD keeps it off in `re(4)` and `em(4)`), so each is
meant to be tried on the machine's own controller first.

**GRO.** With the token, IPv4 input merges the in-order segments of one TCP
connection that are already queued behind a segment into one packet for TCP,
when their headers match (same ports, acknowledgement, window and option bytes;
payload; no SYN, FIN, RST, URG or SACK; at most 64 segments or 65535 bytes). It
adds no latency, because it merges only what is already queued. Only an
established connection takes such a packet whole; anything else is taken apart
and handled segment by segment. `gro_merges` counts the segments merged onto a
head. There is no LRO. Fewer acknowledgements go than one by one would send.

**TSQ.** Unless `tcp.tsq=off`, a connection keeps no more than about a millisecond of
its data (at least two segments, at most 4 MiB) in the transmit queue of such a
device, and holds the rest in TCP, so a fast sender no longer fills the
transmit ring and has segments refused. The completions wake the sender. When a
device's queue is full the connection also bounds itself to half of what the
devices hold of it. A connection through a wireless device (`NET_DEVICE_CAP_WLAN`)
keeps four times as much (about four milliseconds), so that the frames the device
aggregates fill a burst. The effect shows as `send_refused` and the device's
`tx_dropped` staying near 0.

When a token of TSO or GRO is absent, or TSQ is off, nothing of that runs: a segment goes to the device one
at a time, uncounted, and a full ring refuses it, which TCP takes as a failed
send and tries again; every received segment goes to TCP alone. Each part logs
a line when it turns on (`tcp: TCP small queues on`, `ipv4: generic receive
offload on`, `rtl8168: re0 TCP segmentation offload on`, `intel-gbe: em0 TCP
segmentation offload on`). The tokens are listed in
[the kernel boot parameters](kernel-boot-parameters.md#12-network-and-tcp).

## 6. Limits

The values are those of a 64-bit machine (x86_64, arm64, riscv64) unless said otherwise.

| What | Limit | Set by |
| --- | --- | --- |
| Connections a listener holds for `accept(2)`, half-open and established together | 128 (`listen(2)` cuts its backlog to it) | `TCP_LISTEN_BACKLOG_MAX` |
| Fast Open connections waiting for their handshake, system-wide | 64 | `TCP_FASTOPEN_PENDING_MAX` |
| Segments in one connection's send ring | Starts at 768 and doubles up to 4096; a 32-bit board keeps 8 | `CONFIG_TCP_SEND_QUEUE_START`, `CONFIG_TCP_SEND_QUEUE_MAX` |
| Growth of a ring | No more than half the packets the pool has free for held copies | `TCP_SEND_RING_POOL_SHARE` |
| Send buffer | Starts at 1152 KiB; grows with the congestion window to what the largest ring holds; `SO_SNDBUF` fixes it | `TCP_SEND_BUFFER` |
| Receive buffer | Starts at 128 KiB; grows by itself to 4 MiB; `SO_RCVBUF` fixes it; at most 4 MiB for `SO_SNDBUF` and `SO_RCVBUF`; 1 MiB on a 32-bit board | `TCP_RECEIVE_BUFFER`, `TCP_RECEIVE_AUTO_MAX`, `TCP_BUFFER_MAX` |
| Window scale shift of this end | 7 (5 on a 32-bit board) | `TCP_RECEIVE_WSCALE` |
| Standard packets of the network stack's pool | 16384 (32 on a 32-bit board) | `PACKET_BUF_POOL_COUNT` |
| Segment size | At least `TCP_MAXSEG_MIN` (88) for `TCP_MAXSEG`; segments sent are never smaller than 48 bytes whatever the peer offers, less the timestamps option | `TCP_MAXSEG_MIN`, `TCP_SEND_MSS_MIN` |
| Path MTU table | 16 destinations, kept ten minutes | `icmp.c` |
| Fast Open cookie cache (client) | 16 servers | `tcp.c` |
| Small queue limit (TSQ) | 4 MiB | `TCP_TSQ_LIMIT_MAX` |
| Segments merged into one GRO packet | 64, within 65535 bytes of IP length | `ipv4.c` |

The pool is shared: a send ring that grows leaves the receive queues and the
frames that only pass through their share of it, and the receive queues'
shared budget is a quarter of it.
