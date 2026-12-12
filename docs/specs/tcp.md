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
<!-- placeholder: one row per TCP socket option of include/uapi/netinet.h -->

<!-- placeholder: TCP_FASTOPEN on the server and the client, TCP_CONGESTION on an accepted connection, the lower bound of TCP_MAXSEG -->

## 2. TCP_INFO

<!-- placeholder: the relation to FreeBSD 15.0-RELEASE's struct tcp_info (order, types, units) -->

| Field | Type | Unit | Meaning in this system |
| --- | --- | --- | --- |
<!-- placeholder: one row per field of struct tcp_info -->

<!-- placeholder: the fields left 0, the TCPI_OPT_* bits of tcpi_options, the TCPS_* values of tcpi_state -->

## 3. System variables

The run-time switches of TCP are system variables; their types, defaults,
values and manual pages are in
[the net rows of the list of system variables](sysctl.md#net).

<!-- placeholder: for each switch, whether a change affects new connections only or open ones too -->

## 4. Statistics (net.tcpstats)

<!-- placeholder: the version, how a reader of another version reads the header and the entries -->

### 4.1 Header

| Field | Since version | Meaning |
| --- | --- | --- |
<!-- placeholder: one row per field of struct tcp_stats_header -->

### 4.2 Entry

| Field | Since version | Meaning |
| --- | --- | --- |
<!-- placeholder: one row per field of struct tcp_stats_entry -->

### 4.3 Values

<!-- placeholder: the TCP_STATS_HAVE_* bits of features, and the values of cc (TCP_STATS_CC_*), ecn_state (TCP_STATS_ECN_*), bbr_state (TCP_STATS_BBR_*) and cwnd_state (TCP_STATS_CWND_*) -->

## 5. Offloads

TCP segmentation offload (TSO), generic receive offload (GRO) and TCP small
queues (TSQ) are built and are off by default. Each is turned on by a token
of the [kernel boot parameters](kernel-boot-parameters.md), which lists every
boot token of the network stack and its drivers in one section.

<!-- placeholder: TSO (IPv4; the rtl8168.tso=on and intel-gbe.tso=on tokens; no I219, no RTL8125), GRO (TCP over IPv4; its token; what gro_merges counts), TSQ (devices that report completions; its token); what each changes when on -->

## 6. Limits

<!-- placeholder: the listen backlog, the send ring in segments, the receive buffer, the packet pool of 64-bit kernels; each with the name of the constant that sets it -->
