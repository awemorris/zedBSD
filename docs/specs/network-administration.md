# Network administration: the `net` console and managed Wi-Fi

Status: specification

`/sbin/net` is the front end to the system network daemon `networkd`
(tiers and roles: [Networking architecture](../architecture/networking.md)).
This document defines the contract of its two administrative interfaces:

- the wired configuration console, with its candidate, atomic `commit`,
  temporary `commit confirmed` and `rollback`;
- `net wifi`, which keeps saved WPA2-Personal networks in per-account
  credential stores and drives one global Wi-Fi policy owned by `networkd`.

Both are also available as plain command arguments. The wire protocol between
`net` and `networkd` (`ZNV2` on `/run/networkd.sock`, see
[`protocol.h`](../../userland/base/net/protocol.h)) and the rollback program
language are private implementation contracts, not public interfaces. The
manual page is [`net.8`](../../userland/base/net/net.8).

## 1. Configuration file

`/etc/net.conf` is the persistent network configuration. It is a strict
YAML subset written by `net`; the shipped default is
[`userland/base/etc/net.conf`](../../userland/base/etc/net.conf). Top-level keys
are `version` (currently `1`), `interfaces`, `routes` and `dns`. An interface
entry carries `type` (`loopback`, `ethernet`, `vlan`, `bridge`), `enabled`, an
optional `mtu`, an `ipv4` section (`dhcp`, `dhcp-timeout`, `addresses` with
`address` and `prefix-length`) and an `ipv6` section.

The file parser accepts more than the console can apply. What can be applied
(committed) today is:

- loopback and Ethernet interfaces, with at most one IPv4 address each, or DHCP;
- at most one IPv4 route, which must be the default route, plus IPv6 routes;
- static or DHCP resolver intent.

A candidate that names a VLAN, a bridge, several addresses on one interface or
other IPv4 routes is rejected at commit with `EOPNOTSUPP`. The interactive
grammar below edits IPv4 only; the `ipv6` section is read, applied and written
back by `networkd` and `net` but has no console commands.

An interface MTU is written as `mtu: BYTES`, 1280 through 65535. A system that
predates the key cannot read a file that has one (it then applies none of the
file).

## 2. The configuration console

`net` with no arguments opens an interactive console. It loads `/etc/net.conf`
as the startup configuration and keeps an editable candidate only in that
process.

```text
net> configure
net(config)> interface em0
net(config-if:em0)> static ipv4 10.0.0.101 prefix-length 16
net(config-if:em0)> exit
net(config)> commit
Commit complete.
```

| Mode | Commands |
| --- | --- |
| operational | `configure`, `show ...`, `wifi ...` forms of section 5, `help`, `?`, `exit` |
| `config` | `interface NAME`, `show candidate`, `show startup-config`, `show running-config`, `commit`, `commit confirmed MINUTES`, `rollback`, `help`, `?`, `end`, `exit` |
| `config-if:NAME` | `enable`, `disable`, `dhcp [timeout SECONDS]`, `static ipv4 ADDRESS prefix-length BITS`, `no ipv4`, `mtu BYTES`, `no mtu`, `up`, `down`, `end`, `exit` |

`end` returns to operational mode; `exit` goes up one level and, with
uncommitted edits, asks before discarding the candidate.

`mtu BYTES` keeps an MTU of 1280 through 65535 in the candidate; `no mtu`
returns the interface to its device's default. The device's own limit (1500 for
most Ethernet devices, more for jumbo-frame devices) is applied when the value
is set, so a commit with an MTU the device refuses fails and leaves the running
MTU unchanged. The MTU is set before the interface comes up and again when a
cable is reattached. An interface that has an MTU but neither DHCP nor an
address is not configured at startup. `up` and `down` act on the running
interface at once, outside the transaction.

## 3. Transactions

The only transaction commands are `commit`, `commit confirmed MINUTES` and
`rollback`. `MINUTES` is required, 1 through 1440. There is no separate
`confirm` command, no pending-status command, no timer extension and no
non-interactive form of the confirmed commit.

### Ordinary commit

`commit` validates the whole candidate, reconciles the running state toward it
and only after that succeeds publishes `/etc/net.conf` atomically. If a step of
the reconcile fails, `net` reconciles back to the startup intent and leaves the
file unchanged.

### Confirmed commit

Use it when a change might cut off the administration session.

```text
net(config)> commit confirmed 5
Confirmed commit applied; rollback is armed for 5 minutes.
net(config)> commit
Commit complete.
```

`commit confirmed` validates the candidate and arms a complete rollback
program in `networkd` before it changes anything. It does not write
`/etc/net.conf`. A later ordinary `commit` in the same console session
revalidates, reapplies and publishes the candidate, then disarms the rollback
with the session's opaque token. Only one confirmed transaction may be pending.

If the console, its terminal or its remote connection is lost, the candidate
and the token cannot be recovered or adopted by another process. The previous
running intent comes back when `networkd`'s monotonic timer expires, or when
another authorized administrator runs `rollback`. A restart of `networkd`
forgets the volatile timer; since `/etc/net.conf` was never replaced, the next
boot uses the last committed configuration.

`rollback` discards local edits and reloads the candidate from
`/etc/net.conf`. If a confirmed transaction is armed (by anyone), it first asks
`networkd` to execute its saved rollback immediately.

### Concurrency and durability

One configuration writer at a time: every writer serializes through the root
mode-0600 lock file `/run/net.conf.lock`. Publication of the file happens before
the rollback is disarmed. If all bounded attempts to disarm fail after
publication, `net` exits nonzero and reports `outcome uncertain` instead of
claiming success.

## 4. Wired management commands

```text
net lan enable
net lan disable
net lan set IF dhcp [--dns A[,B]]
net lan set IF static ADDRESS NETMASK [ROUTER] [--dns A[,B]]
net startup
```

- `lan enable` reads `/etc/net.conf`, configures an enabled loopback
  interface itself and hands the wired interface entries to `networkd`, which
  then brings each interface up and configures it as its cable comes and goes.
  It returns when `networkd` has recorded the policy. `networkd` never opens
  `/etc/net.conf` for this; `net` reads and sends it.
- `lan disable` stops `networkd` managing the wired interfaces and leaves them
  as they are.
- `lan set` configures one existing wired interface (not loopback, not a radio)
  with DHCP or a static IPv4 address, netmask and optional router, and one or
  two name servers. `networkd` validates the values, rewrites that
  interface's entry in `/etc/net.conf` atomically under the writer lock
  (touching only the default route and the name servers the command names), and
  applies it at once. An unknown interface fails with `ENODEV`; an armed
  confirmed transaction makes it fail with `EBUSY`. A saved but not applicable
  entry reports `saved, but could not be applied now`. Every outcome is logged
  with the caller's effective UID.
- `startup` is what the boot runs (the `networking` oneshot service, as root,
  [`networking`](../../userland/base/init/services/networking)): `lan enable`,
  then Wi-Fi `enable` from a detached process unless Wi-Fi was turned off
  (section 8). When the service's `wait` setting in `/etc/rc.conf` is `true`,
  `yes` or `1`, it then waits up to 30 seconds for an interface to get an
  address and fails with `no interface was configured within 30 seconds` if
  none does.

Root may run all of them. A member of the `network` group may run `lan set`;
`lan enable`, `lan disable` and `startup` are root's. The older argument
forms `net up`, `down`, `dhcp`, `static`, `defaultroute` and `dns` remain as
recovery primitives and have no confirmed-commit semantics.

## 5. Wi-Fi commands

The supported high-level interface is `net wifi`. No command accepts an
interface name; naming `wlan0`, a file path or a credential in `enable`,
`disable`, `list`, `connect` or `disconnect` is a syntax error.

```text
net wifi add SSID [--password PASSWORD] [--auto yes|no]
net wifi modify SSID [--password PASSWORD|-] [--auto yes|no]
net wifi delete SSID
net wifi enable
net wifi disable
net wifi list
net wifi connect SSID
net wifi disconnect
net wifi session open|close [account]
```

The same forms work in the console, without the leading `net`. An SSID is 1 to
32 bytes. Each option may be given once.

The supported security is WPA2-Personal with CCMP. The radios are those with
a kernel driver (RTL8822B over USB, Intel AX211 and 8265). WPA3, DFS channels, roaming
and access-point mode are not supported.

### Saving networks

`add`, `modify` and `delete` change the credential store of the account that
runs them; no account changes another's store.

- `add` saves a network that is not saved yet. `--auto` defaults to `yes`
  (eligible for automatic joining); `--auto no` makes it explicit-`connect`
  only. Adding a saved SSID fails.
- `modify` changes only what it is given (`--password`, `--auto`; at least one
  is required) and keeps the profile's place. An unsaved SSID fails.
- `delete` forgets a profile. If the current connection was made with that
  profile's key, `networkd` leaves the network and searches again.

The key need not be on the command line. `add` without `--password`, and
`modify --password -`, read it from standard input: from a terminal after a
`Password:` prompt with echo off, otherwise as one line. Empty input and keys
longer than 63 characters are refused. A key given with `--password` is visible
to the shell and its history; `net` wipes its own copies, and the interactive
console keeps `wifi add` and `wifi modify` lines out of its history.

After a change `net` notifies `networkd` that a store changed. The notice
carries no account, key or SSID; `networkd` takes the account from the socket's
peer credentials. If the notice fails, the change stays saved and `net` warns
`Wi-Fi network saved; networkd notification failed`.

### Login sessions

An account's own store is used for automatic joining only while that account
has an open login session. `sessiond` runs `net wifi session open UID` after a
login and `net wifi session close UID` after the logout, as root; without an
operand the command concerns the caller. Root may name any account; a member
of the `network` group may name only itself. At most 8 sessions are listed; a
further `open` fails with `ENOSPC`, and reopening a listed one makes it the
newest. The list is empty when `networkd` starts. After an automatic login
at boot, `networkd` starts later than the session, so `sessiond` repeats the
`open` until `networkd` answers, for up to 180 seconds. It sends the `close`
only once the `open` has been accepted or given up, so the two arrive in
order.

Closing a session removes that account's store from the candidates. If the
account owned the policy, the policy goes back to root, the connection ends
and the search restarts; if the current key came from the closing account's
store, the connection ends and the search resumes. Closing root's session ends
nothing.

## 6. Authority and credential stores

```text
person, sessiond or desktop
        |
   /sbin/net
        |   /run/networkd.sock (root:network, 0660, SO_PEERCRED)
   root networkd ---- /sbin/wifi ---- WLAN ioctls and link state
        +---------- /sbin/dhcpc  --- IPv4 lease, route, resolver
```

`networkd` takes the caller's effective UID from the kernel; no request field
can select or impersonate an account. A WLAN request never carries a
passphrase, a profile record or an interface name. `networkd` locates each
store from the account, reads a credential only when needed, passes it to one
private `/sbin/wifi` child on descriptor 4, and wipes its copies when the child
ends.

The enabled policy has one owner account. Root and every member of the
`network` group may `enable`, `disable`, `connect` and `disconnect`, whoever
owns the policy. `enable` makes the caller the owner; a `connect` by a
non-owner moves the policy to that account and takes the key from that
account's store. Anyone else gets `EPERM`.

### Store location and format

| Effective UID | Store |
| --- | --- |
| 0 | `/etc/wifi.conf` (the system's store) |
| other | `.wifi.conf` in the home directory of the UID's passwd record |

`HOME` is never consulted, so `sudo net wifi add` updates the system's store.
The store, its lock and its temporary file must be single-link regular files of
the expected owner with mode `0600`; symlinks, replacement races, unsafe
directory ownership and group- or world-writable parents are rejected. Every
change is one locked rewrite: read, parse, change, write a same-directory
temporary file, read it back and validate it, sync, rename. A refused change
leaves the store as it was.

```text
wifi-conf 1
network "EXAMPLE-SSID" wpa2-personal-ccmp "REPLACE-WITH-SECRET" auto
network "MANUAL-EXAMPLE" wpa2-personal-ccmp "ANOTHER-PLACEHOLDER" manual
```

The final newline is required. SSIDs are 1 to 32 decoded bytes; passphrases are
8 to 63 printable ASCII bytes. Quoted fields accept `\"`, `\\`, `\t`, `\n`,
`\r` and `\xHH`; an embedded NUL is an error. Limits: 32768 bytes per file, 512
per line, 64 profiles, 4096 decoded passphrase bytes in total. Duplicate SSIDs,
unknown security or mode words, carriage returns, malformed escapes and
trailing syntax are errors. Use the commands rather than editing by hand.

## 7. Selection and state

At most one managed connection exists across all radios.

| State | Meaning |
| --- | --- |
| `disabled` | No policy owner; managed radios are down |
| `auto-searching` | Policy enabled; radios scan and automatic selection runs |
| `connected` | One radio owns the managed L2/L3 connection |
| `manual-disconnected` | Owner kept and radios scan, but automatic selection is off |

`connecting`, `reconnecting` and `disconnecting` may show briefly in `list`.

`net wifi list` prints, per radio, `interface=NAME snapshot-age-ms=AGE
scan-snapshot=available` (or `not-yet-observed`) followed by its scan cache,
never credentials. The last line is the policy record:

```text
wifi state=STATE interface=NAME owner=UID store=UID sessions=LIST ssid=HEX rejected=LIST scan=N
```

`interface`, `store`, `ssid` and `sessions` are `-` when empty; `ssid` is
lower-case hex; `rejected` is `UID:SSID-IN-HEX` items. The scan cache is a
non-blocking snapshot; an empty list while scanning is not proof that no access
point exists.

Automatic joining reads candidate stores in this order, and an SSID given by an
earlier store is not taken again: the open sessions' stores (newest session
first), the owner's store, the system's store. A missing or unreadable store
adds nothing. Within a store, `auto` profiles are tried in file order. The
first radio, in stable discovery order, that reports a supported visible
candidate wins without waiting for the other radios' scans; the losing scans
stop. DHCP starts only after WPA2 authorization succeeds, and only the selected
radio owns managed IPv4.

A network that refuses a saved key during the handshake is remembered (at most
8, oldest dropped first) and automatic joining skips that key. The memory is
cleared when that store changes, when an explicit `connect` with that store
succeeds, and when Wi-Fi is turned off.

- `enable` validates the caller's store and enumerates the radios. If the
  caller already owns a healthy connection, nothing changes. Otherwise the
  previous connection is retired, the caller becomes owner, usable radios come
  up and association continues in the background. Zero radios is a valid
  `auto-searching` state that waits for hotplug.
- `connect SSID` needs an enabled policy and an exact saved profile (`auto` or
  `manual`) in the store it uses. It retires the current connection and waits
  up to 30 seconds for a radio that sees the network. A failed explicit join
  leaves `manual-disconnected`: no other network is joined until someone joins
  one or turns Wi-Fi off and on.
- `disconnect` cancels managed work, retires the L2/L3 state, enters
  `manual-disconnected` and leaves the radios scanning.
- `disable` retires managed state, lowers all radios, clears the owner and the
  remembered refusals, and enters `disabled`.
- A store change reported to `networkd` restarts a running automatic search when
  the changed store is a candidate.
- On carrier loss from `connected`, `networkd` enters `reconnecting`, rereads
  the store the key came from and starts exactly one ordinary connection attempt
  for the same SSID with a bounded window. Success returns to `connected`;
  failure removes the stale state and settles in `auto-searching`. There is no
  nested daemon retry.
- At startup `networkd` signals readiness only after every detected radio has
  been normalized (disconnect, scan stop, interface down); normal exit repeats
  that. A normalization failure prevents a clean readiness or exit.

`dhcpc` writes first-offer and bound events to its standard output and failures
to its standard error; run by `networkd`, they are in `/var/log/messages`. An
offer is progress, not a lease: check `net wifi list` and the interface address
before concluding the connection works.

### Failures

- `connect` while disabled fails with `Wi-Fi is disabled`; an unknown SSID
  gives `ENOENT`, no radios `ENODEV`, no radio seeing the network within the
  window `ENETUNREACH`, a refused key `EACCES`.
- `enable`, `connect` and `disconnect` give `EBUSY` while a `disable` is still
  retiring.
- An error before any change keeps the previous policy; an error after changes
  retires the transaction's work before reporting.
- Incomplete retirement is reported as degraded and retried by `networkd` with a
  back-off of up to 60 seconds.
- `networkd` logs the stage at which an operation failed, never a key or SSID.
- Client waits: `enable` and `connect` 105 seconds (90 of work plus 15 of
  transport margin); `disable`, `disconnect`, `list` and `session close` 45
  seconds; the store-change notice and `session open` 17 seconds.

`/sbin/wifi` is a privileged low-level primitive (`up`, `down`, `search`,
`list`, `status`, `connect`, `disconnect`, with an explicit interface). Its
`connect` puts the passphrase in argv and does no DHCP, interface choice or
policy. Routine administration uses `net wifi`.

## 8. Wi-Fi across boots

The `networking` service runs `net startup` at boot: wired interfaces first,
then Wi-Fi `enable` from a detached process, so association never delays the
boot. The policy enabled this way is root's, and the boot joins from the
system's store.

A successful `disable` creates the empty file `/var/db/wifi-off`; a successful
`enable` removes it. While it exists `net startup` prints `Wi-Fi stays off, as
it was turned off` and does not enable Wi-Fi. A failure to create or remove the
file is logged and otherwise ignored.

## 9. Source

| Contract | Source |
| --- | --- |
| Console grammar, command forms, transactions | [`net/main.c`](../../userland/base/net/main.c) |
| `net.conf` parser and atomic writer, lock | [`net/netconf.c`](../../userland/base/net/netconf.c) |
| Wired reconcile and rollback generation | [`net/reconcile.c`](../../userland/base/net/reconcile.c) |
| Store grammar and limits | [`net/wifi-conf.c`](../../userland/base/net/wifi-conf.c) |
| Store selection and locked rewrite | [`net/wifi-store.c`](../../userland/base/net/wifi-store.c) |
| Socket, permissions, sessions, refusals, off marker | [`networkd/main.c`](../../userland/base/networkd/main.c) |
| Confirmed-commit timer and rollback | [`networkd/confirmed.c`](../../userland/base/networkd/confirmed.c) |
| Managed WLAN states, link-loss recovery | [`networkd/managed-wlan.c`](../../userland/base/networkd/managed-wlan.c) |
| L2 primitive | [`wifi/main.c`](../../userland/base/wifi/main.c) |
| Login and logout notices | [`sessiond/session.c`](../../userland/desktop/sessiond/session.c) |
