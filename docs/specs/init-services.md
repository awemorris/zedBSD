# Init and service management

Status: specification

zedBSD boots through the native `/sbin/init` ([source](../../userland/base/init/main.c)).
There are no runlevels, no SysV or BSD startup scripts and no shell inside
PID 1. Persistent service policy is strict YAML data in `/etc/rc.conf`; what a
service runs is described by a separate assignment file `/etc/service.d/NAME`.
The administrator's tool is `/sbin/service`
([source](../../userland/base/service/main.c)), which talks to PID 1 over the
ZSV1 control protocol.

## Boot sequence

1. PID 1 first asks the kernel to keep its messages off the console
   (`KERN_SYSTEM_CONSOLE_LOG`, [control devices](control-devices.md)); they
   stay in the log that `dmesg` reads, and a kernel without the request is left
   as it is. It then creates `/run`, `/var` and `/var/log` and removes the
   previous boot's marks (`/run/desktop-shown`, `/run/session-running` and
   `/run/autologin-done`).
2. It loads one complete `rc.conf` snapshot (the release's
   `/etc/defaults/rc.conf` under `/etc/rc.conf`, see below) and applies its
   `hostname`.
3. It runs `/sbin/mount` and `/sbin/swapon` synchronously. These commands, not
   init, read `/etc/fstab`.
4. It opens the boot timeline `/var/log/init.log`, loads the service
   definitions, creates the root-only socket `/run/init.sock`, starts the
   enabled services (see [Boot order](#boot-order)) and prints
   `init: system running`.

An invalid startup `rc.conf` is never used in part: init reports the failure,
reads `/etc/defaults/rc.conf` alone (or nothing when that cannot be read
either), enables `getty_console` over it, and writes
`init: starting only the defaults and the console login; correct /etc/rc.conf and restart`
before the login, so the file can be corrected on the console. A reload of an
invalid file is refused and changes nothing. Network addresses,
routes, DNS and DHCP are not `rc.conf` options. They live in `/etc/net.conf`
and are applied by the `net` oneshot after `networkd` is ready
([network administration](network-administration.md)).

## `/etc/rc.conf`

`rc.conf` is a small fixed YAML-shaped format, not general YAML and not shell:

```yaml
version: 1
hostname: zedbsd

services:
  cron:
    enabled: true
  ntpdate:
    enabled: false
    settings:
      servers: "pool.example.net time.example.net"
```

- The top-level keys are exactly `version` (must be `1`), `hostname` and
  `services`.
- A service has a Boolean `enabled` and may have a Boolean `optional`
  (default false). An `optional` service may have no definition in
  `/etc/service.d`; init then does not report it, so a package that is left
  out of an image is tolerated.
- A setting is text that a program of the service reads: `ntpdate` reads
  `servers`, and `networking` reads `wait`, which makes `net startup` wait up
  to 30 seconds for an interface that has an address the machine can be reached
  at. A setting that switches something is on with `on`, `yes`, `true` or `1`
  and off with `off`, `no`, `false` or `0`.
- A setting with a name no program reads is kept and does nothing. It does not
  make the file invalid, so going back to an older release does not take the
  logins and the network away, and a writer writes it back.
- Service and setting names are at most 63 characters of letters, digits,
  `_` and `-`.
- Indentation is exactly two spaces. Tabs, duplicate keys, unknown keys other
  than settings, sequences, flow collections, anchors, tags, document markers,
  multiline scalars, inline comments and escapes are rejected. Blank lines and
  full-line comments are allowed. Plain strings use only letters, digits and
  `. _ - / :`; others need one matching pair of single or double quotes, and
  a quoted string cannot contain its own delimiter.
- The model holds at most 32 services and 8 settings per service, counted on
  the merged result of the two files.
- The definition of a service declares the settings its program reads (see
  `options` below), and `service option` lists and changes them. At the start
  init writes one line for each setting of a loaded service that the definition
  does not declare (`init: NAME: SETTING is not an option of this service`);
  a reload says nothing.

**Defaults.** The release carries `/etc/defaults/rc.conf` in the same format.
A reader (init, `service`, `net`, `ntpdate`, the session manager) loads it
first, if it exists, and then lays `/etc/rc.conf` over it one key at a time:
`hostname`, and for each service `enabled`, `optional` and each setting by
name. A service that only `/etc/rc.conf` names is added, and a key that
`/etc/rc.conf` leaves out keeps the defaults' value. The defaults file may
leave out `hostname` (`/etc/rc.conf` still has it) and may be missing, as on a
system from before it existed. If `/etc/rc.conf` is missing, the defaults
alone are used when they make a complete configuration, otherwise the load
fails as for a missing `rc.conf`. A defaults file that exists but is invalid
fails the load. The file is replaced by an upgrade (`etc/defaults` is system
`/etc` content for sysinst); `/etc/rc.conf` is the machine's and is never
replaced. Today it holds three services, all enabled and optional:
`prune_moved`, whose service definition comes with sysinst; `accountd`, the
online account daemon; and `boot_confirm` (bootconfirm(8)), which makes the
settings saved in the boot menu the usual ones once a start with them reaches
the login.

Load and reload are all-or-nothing: a failed reload keeps the last valid
policy in memory and leaves running services alone.

**Persistent updates.** `service enable NAME`, `service disable NAME` and
`service option NAME set|unset` take an exclusive `fcntl()` lock on
`/etc/rc.conf.lock` (mode `0600`), re-read the latest file, and change only the
line of the key they set, or add the lines that key needs (a `settings:` block,
or the service itself); comments, blank lines and every other byte stay. The
result is written to a temporary file in `/etc`, `fsync()`ed, read back to check
that it says what was meant, and renamed over `/etc/rc.conf`, keeping its mode
and owner, while the lock is held. A service that `service option` adds takes the
`enabled` state the defaults give it, or `false`. The writer reads and writes
`/etc/rc.conf` alone, so the keys of the defaults file are never copied into
it: enabling a service that only the defaults name adds just `enabled: true` for
it. A failure before the rename leaves the old file. Readers need no lock.

## `/etc/service.d/NAME`

One regular file per service. Blank lines and full-line comments are
ignored; a setting is `name=value`, optionally with one matching pair of
quotes around the value. It is data, not shell code. At most 32 definitions
are loaded, each with at most 16 argument fields.

| Key | Meaning |
| --- | --- |
| `type` | `daemon` (default), `oneshot` or `respawn`. `respawn` is a `daemon` that is not given up for ending often (see [Supervision and restart](#supervision-and-restart)); `restart` decides whether it is started again |
| `command` | Absolute path of the executable; required |
| `arguments` | Whitespace-separated argv fields; no shell quoting |
| `after` | Comma-separated ordering dependencies |
| `requires` | Comma-separated hard dependencies; they must be enabled and succeed, otherwise this service is skipped |
| `restart` | `no` (default), `always` or `on-failure` |
| `notify-fd3` | `on` enables the readiness protocol; not allowed for `oneshot` |
| `notify-timeout` | Readiness deadline in seconds, 1 to 300; default 10 |
| `required` | Parsed as metadata; it does not make a boot failure fatal |
| `replaces` | A service this one stands in for. While this one is enabled the other is not started (it shows as skipped); when this one ends and is not restarted, the other starts. Not applied while the system is stopping. The graphical login `greeter` replaces `getty_console` |
| `desktop` | `yes` for the service that shows the desktop (`greeter`) |
| `options` | Comma-separated names of the settings the program reads, at most 8, each at most 56 characters; `service option` lists them in this order |
| `option-NAME` | `switch on\|off DESCRIPTION` (a switch and its default) or `text DESCRIPTION` (default empty), one for each listed name. A key init and `service` do not know is skipped, so an older release reads the definition |
| `late` | `yes` for a service the login does not need at once (network, sound, Bluetooth, removable media, sshd, cron, the clock, `homes`) |
| `last` | `yes` for the console's login (`getty_console`): it is started when every other service has been started. No service can be ordered after it |

**Standard streams.** Init starts a service, at the boot, again after its end
and for `service start` alike, with its standard output on `/dev/null` and its
standard input and standard error on the console. What a program says of its
usual work therefore does not reach the console, while the reason of a failure,
written to the standard error, does. A program run by hand keeps its output. A
service that is meant to use the console opens `/dev/console` itself, as `getty`
does; no key in the definition is needed. What must be read later belongs in the
system log. If `/dev/null` cannot be opened, the service is started with the
console as its standard output.

Daemons must stay in the foreground: init tracks the child PID directly, and
pidfiles and double-forking are not used. `service reload` reloads the YAML
policy only; it does not re-read definition files edited after boot.
The definitions shipped in the base system are under
[userland/base/init/services](../../userland/base/init/services).

## Boot order

Unless the boot asks for the kernel's messages on the console
(`kmsg=console`, the debug boot), the graphical login (`login=graphical`)
comes first: it starts before the network and the other late services so the
machine is usable as soon as possible. Init starts enabled services in two
rounds:

1. Every service that is not `late`, in dependency order. A late service named
   in `after=` is not waited for; a service that `requires=` a late one waits
   for the second round.
2. Everything still waiting, in dependency order. The round first waits for
   the desktop to take the display, so the late services do not compete with
   its start: `sessiond` creates `/run/desktop-shown` when the session or the
   login screen has the display, or when its first start failed. Before that,
   and only then, `sessiond` shows the system's line (`kern.banner`) on the
   text console for one second (not with `kmsg=quiet`), so the second round
   starts that much later; Ctrl-C in that second gives the boot to the
   console's login. Init starts
   the round when the mark exists, when no `desktop` service runs any more,
   or after 30 seconds. A boot whose login is the console getty starts the
   round at once.

The console getty (`last=yes`) starts after both rounds, and after init has
written `init: system running`, in every boot. What the services write to their
standard error while they start, and why one did not start, then stands over the login prompt, and
the prompt is the last line. A graphical login that gives the screen back
during the rounds is followed by the getty in the same place; one that ends
later is followed by it at once. A daemon keeps what it reports after its start
in the system log and does not write it to the console.

The debug boot starts everything in one round in dependency order, so the
network is up before the login. A boot with no `kmsg=`, or `kmsg=quiet`, is
not a debug boot.

Init records its progress in `/var/log/init.log`, a new file each boot. Each
line is the time in seconds since the kernel started (millisecond precision),
an event and the service or step, for example `5.426 start greeter`,
`5.427 running greeter`, `5.527 round login-started`, `9.044 desktop shown`,
`5.651 system running`.

## FD 3 readiness

For `notify-fd3=on`, init passes an open descriptor 3 and sets
`KERN_NOTIFY_FD=3` in the child's environment. The daemon writes exactly one
newline-terminated record:

```text
READY
```

or `FAIL CODE reason`, where `CODE` is a positive decimal integer and the
reason has no control characters. Extra records, malformed or oversized text,
early EOF or a timeout fail the start; init terminates and reaps the child and
any `requires` dependents are skipped. This is separate from ZSV1.

`networkd` gives itself 120 seconds: a disk that is slow or busy at the boot can
hold its program back for longer than the default, and a start that is given up
leaves the machine without its network until someone starts it. A `networkd` that
ends before it is ready still fails at once.

A child that has not ended is sent `SIGTERM`, and `SIGKILL` five seconds
later. A process that has not exited five seconds after that is left behind,
and the boot goes on.

The wait ends early when a halt, power-off or reboot is asked for. A service
that was still starting is then neither ready nor failed: its process stays on
record and the shutdown stops it with the others. A record that is already in
the pipe still counts.

## ZSV1 control protocol

Privileged clients control PID 1 through `/run/init.sock`, a mode `0600` Unix
stream socket. Version 1 accepts only these newline-terminated requests
(at most 256 bytes):

```text
ZSV1 LIST
ZSV1 SHOW NAME
ZSV1 START NAME
ZSV1 STOP NAME
ZSV1 RESTART NAME
ZSV1 RELOAD
ZSV1 HALT
ZSV1 POWEROFF
ZSV1 REBOOT
```

A client sends one request, calls `shutdown(SHUT_WR)` and reads the response.
PID 1 waits for EOF before acting and applies a five-second receive deadline.
While PID 1 waits for a service (a oneshot to end, a readiness record, the end
of a service whose readiness failed, or the pause before a restart) it answers
`LIST`, `SHOW`, `RELOAD`, `HALT`, `POWEROFF` and `REBOOT`; it holds up to eight
other requests until the wait is over and refuses more with `EBUSY`
(`service-starting`). A held `START` of a service that has come up since the
request was held, and still runs, is answered `OK started`; a `START` of a
service that was running already is refused as before (`EBUSY`,
`start-failed`). A oneshot is not counted as coming up: a `START` of it that
arrives while it runs starts it again after it has ended. Once a halt,
power-off or reboot was asked for, it takes no more connections.
Response lines are at most 512 bytes and the response ends exactly once with
`ZSV1 END`:

```text
ZSV1 SERVICE networkd running 1 184
ZSV1 AFTER syslogd
ZSV1 OK reloaded
ZSV1 END
```

A failure is `ZSV1 ERROR ERRNO REASON` followed by the end record. Input that
is not ZSV1 is rejected; there is no unversioned fallback and clients never
parse display text. A service is in one of six states: `stopped`, `starting`,
`running`, `completed`, `failed`, `skipped`. `LIST` and `SHOW` each answer
from one coherent snapshot. The shared client
([source](../../userland/base/service/zsv1-client.c)) uses one 310-second
monotonic deadline for connecting, sending and receiving, and validates record
types, success tokens, names, counts and sizes before accepting a result. A
caller that must not wait long passes its own deadline; the power request of
sessiond (the graphical login's session manager) waits 3 seconds.

## `/sbin/service`

Every command requires effective UID 0 before init is contacted or policy is
changed, except listing options, which reads files that anybody may read.

```sh
service list
service show [NAME]
service status NAME
service start|stop|restart NAME
service enable|disable NAME
service reload
service option NAME [list]
service option NAME set OPTION VALUE...
service option NAME unset OPTION
```

`list` and `show` without a name print the same name-sorted table of
`NAME STATUS ENABLED PID` (`-` when there is no live process). `show NAME` and
`status NAME` are aliases and add `type`, `command` and arguments, `restart`
and the sorted direct `AFTER` and `REQUIRES` lists (no transitive state).

`start`, `stop` and `restart` do not touch `rc.conf`. `enable` and `disable`
do not start or stop anything: they verify the definition, atomically change
the service's `enabled` Boolean and then request ZSV1 `RELOAD`. If the file
changed but the reload fails, the command says that the persistent policy
changed and the runtime policy may be stale. It does not restore the old file,
because that could overwrite a concurrent writer; a later reload or reboot
reconciles. A reload does not start a newly enabled service or stop a newly
disabled one.

`option` asks init nothing: it works on the definition, `/etc/rc.conf` and the
defaults, so it also works while init does not answer. `list` prints a table of
`OPTION VALUE FROM DESCRIPTION`, where `FROM` is `set` for a line of
`/etc/rc.conf` and `default` otherwise (the defaults file's value, or the
declared default); settings of `/etc/rc.conf` that are no option follow. `set`
takes a switch's words and saves `on` or `off`, joins several words of a value
by one space, and refuses a name the definition does not declare. `unset` takes
the line out, also of a setting that is no option. A change takes effect the
next time the service starts; neither command restarts it.

**Exit status:** `0` success, `1` authorization, configuration, transport,
protocol, timeout or operation failure, `2` invalid command grammar.

Without arguments `service` opens an interactive console (`service>`) with the
same commands plus `help`, `?`, `exit` and `quit`. Each command makes a fresh
ZSV1 exchange. The input grammar is not a shell: only space and tab separate
fields, there is no quoting, expansion or redirection, at most 16 fields are
accepted, a line is at most 511 bytes (a longer line is consumed whole and
rejected), and only printable ASCII is accepted. At a terminal the line is
edited with the system's line editor (libedit, the one of `sh`), which also
calls back earlier lines; a pipe or a file is read as it is. There is no
`save`, `commit` or candidate configuration, and no completion.

## Supervision and restart

When a supervised child exits, `restart=always` starts it again and
`restart=on-failure` does so only after a non-zero or signalled exit. Init
waits one second before each. A service that ends within 60 seconds of being up
is counted, and one that ran longer starts the count anew: after five such
restarts in a row a service that ends soon again is not started again. A
`respawn` service (the console's getty) is not given up, because its ends are
what people do at the terminal: from then on init waits five seconds before each
start. Only when its program cannot be run (it exits with 127 within a second)
is it given up like the others. A service that is not started again releases the service it replaces.
Once a halt, power-off or reboot was asked for, nothing is started: neither the
service that ended nor the one it replaces, nor one that a held request asks
for (`ECANCELED`, `start-failed`).

A child that ends while init stops another service (for a `STOP` or `RESTART`
request) is collected by that stop, and nothing is started inside it. Once the
stop is over, init treats that service as it treats any other that ended: it
is restarted, or releases the service it replaces. A `STOP` or `START` of it
carried out before then settles it instead.

## Shutdown

`halt`, `poweroff`, `reboot` and `shutdown` use the typed ZSV1 client. PID 1
schedules the action only after the full `ZSV1 OK scheduled` and `ZSV1 END`
response has been sent. Signals to PID 1: `SIGTERM` halts, `SIGINT` reboots,
`SIGUSR1` powers off, `SIGHUP` reloads the policy, and `SIGUSR2` (sent by the
kernel on a thermal emergency) forces a power-off with shortened grace periods.
Once the shutdown has begun, no other signal or request changes its action;
only a thermal emergency turns it into a power-off.
The `kill` built into the shell sends these, so an open root shell can stop the
system when the disk that holds `poweroff` is gone. Init itself starts no
program to shut down, and at its start it locks the segments of its program, the
C library and the loader and 64 KiB of its stack in memory (`mlock`, about 1 MiB),
before the swap is turned on: a page of them that had to be read from a disk that
is gone would end init, and only process 1 may turn the power off. The services
do not inherit the locks. Where a lock fails, init says so on the console and
goes on.

A short press of the power button powers the system off in the same order when
no desktop is there to answer it: on a machine without the graphical login, on
one that gave the screen back to the console, and while `sessiond` starts a
desktop that ended again. Init hears the button on `/dev/system`
(`KERN_SYSTEM_EVENT_POWER`) once the boot has started every service, and reads
it when its loop comes round, within a second. While a service marked
`desktop=yes` runs and `/run/login-shown` exists, the login screen or the
desktop has the display and answers the button itself, and init passes the press
over. The sleep button does nothing on the console.

A press that belongs to a sleep is not a request to power off. Init follows the
sleep by the events that come with the button's: a press between `sleep.begin`
and `sleep.end` (or `sleep.failed`) is passed over, as it woke the machine or
came while the machine was waking. A press within two seconds of the end is
passed over too, because some firmware reports the button's release as another
press. This holds whatever ended the sleep: the reason in `sleep.end` does not
always name the button when the button woke the machine.

The shutdown begins when init is back in its loop, so what init may be waiting
for bounds how late it begins:

| Wait | Limit | When a halt, power-off or reboot is asked for |
| --- | --- | --- |
| `/sbin/mount`, `/sbin/swapon` and `fsck` at the start of the boot | none | Seen when the command has ended; the control socket does not exist yet |
| The readiness record of a service | `notify-timeout` | Ends the wait at once |
| The end of a service whose readiness failed | 5 seconds after `SIGTERM`, 5 more after `SIGKILL` | Ends the wait at once |
| The end of a oneshot | none | Ends the wait at once |
| The desktop taking the display | 30 seconds | Ends the wait at once |
| The pause before a restart | 1 second; 5 for a `respawn` service that keeps ending soon | A signal ends it; a request is answered after it |
| A request being received | 5 seconds | Carried out next |
| A `STOP` or `RESTART` request | 5 seconds after `SIGTERM`, 5 more after `SIGKILL` | Carried out next |

Init stops the services in the reverse of the loaded definition order (it is
not a computed reverse dependency order), sending `SIGTERM`, waiting up to five
seconds and then sending `SIGKILL`. It then stops every remaining process
the same way, calls `sync()` and asks `/dev/system` for the final action
(`KERN_SYSTEM_HALT`, `KERN_SYSTEM_POWEROFF` or `KERN_SYSTEM_REBOOT`). If the
kernel cannot cut the power, init halts instead. If the kernel refuses the
action because the volumes cannot be written, init retries (every 5 seconds,
then every 60 seconds, with a warning) and does not halt or reset while the
kernel refuses. The kernel writes the volumes with no record of a failure
before the others, and leaves the rest of a volume that fails for the first
time to the next try. It gives up on a volume once the time spent on its
failing writes, and the waits between tries in which nothing more of it was
written, reach one minute, counted for each volume by itself: it then gives
up what it still held for that volume, names the volume in its log and goes
on. A volume that is written without failures, however slowly, is waited for,
and so is one whose writes pass when they are tried again: in the same sync,
whose time is not counted, or at the next try, as long as the try in which
its failures reach a minute wrote something more of it. A minute reached in a
try that wrote nothing more, while files of the volume are still to be tried,
leaves them to the next try, the first try included (where one request alone,
retried within its driver, can take longer), at most twice until the volume
writes on; otherwise it gives the volume up. Files never tried are written
before those that failed, and two of the failed ones with something left to
write are tried again when the next try asks for it, or once no other file is
left.
A shutdown preparation that fails, or a power cut that the platform cannot
make, also shows the text console again, even after a quiet boot
(`kmsg=quiet`), so that init's warning and the kernel's line can be read once
the display has gone back to the console. So does a preparation that still
writes after 5 seconds: the kernel then says, and every 10 seconds after, which
volume it is writing, for how long, how many files it has left of those it had,
how much was written and that turning the power off loses what is left, until
the disks are flushed. A try that fails ends with a line that says what is left,
and until the next try the kernel goes on saying every 10 seconds that one is
waited for. For example: `shutdown: still writing /home (nvme0n1) after 25 s:
files left 34 of 40 (160 KiB when this try began), 24 KiB written; do not turn
the power off, or what is left is lost`. So does a disk whose cache could not
be written back or flushed at the end. A disk whose medium is gone does so
only where blocks of its cache that it had not taken were lost with it, and
the kernel then says how many. A display
that its driver cannot give back to the console shows none of these.

If init itself ends, the kernel writes the volumes out in its place
([kernel-and-hal](../architecture/kernel-and-hal.md#when-init-ends)). It
differs from the shutdown above: it waits at most 300 seconds and then goes
on even if a volume could not be written, whereas a shutdown that init asks
for is refused until the volumes are written or given up.

## Diagnostics

- `service: effective UID 0 is required`: authorization failed before any
  operation.
- `service: init request failed: ...`: socket, timeout or other transport
  failure.
- `service: init rejected request: REASON (errno N)`: a typed PID 1 error.
- `service: invalid ZSV1 ... response`: framing, bounds or the success token
  did not match.
- `init: dependency cycle: NAME`: no dependency-ready order exists.
- `init: NAME: SETTING is not an option of this service`: a setting in
  `rc.conf` that the service's definition does not declare.
- `init: waiting for NAME to be ready`: the service has not written its FD 3
  record three seconds after its start; said once, and init goes on waiting.
- `init: NAME readiness timeout`: the FD 3 deadline expired.
