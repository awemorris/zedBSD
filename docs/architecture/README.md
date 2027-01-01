# Architecture

Status: current navigation index

Architecture documents give the external design of each subsystem: its
purpose, its parts and their boundaries, and the reasons for them. They state
the target design; the implementation follows ([rules](../style.md)).

---

## 1. Kernel, Hardware & Platform Layer

- [Kernel, HAL and driver boundaries](kernel-and-hal.md):
  Ownership, storage paths, display paths, public interfaces and implementation limits.
- [Base ABI version](base-abi.md):
  The integer that names the interface between built programs and the base
  system, the rule for raising it, where it is published and how `pkg` and
  the ports use it.
- [System software: sysinst](system-software.md):
  The single command that installs and updates the base system and the
  packages, and the records it keeps.
- [C compiler toolchain](cc-toolchain.md):
  The base system's own C compiler, assembler and link editor: programs,
  parts, targets, object formats and language versions.
- [Regular expressions of the C library](libc-regex.md):
  The `regcomp` family: its files, the stages of a match, which match is
  chosen, the limits and the locale.
- [HAL and BSP architecture](hal-and-bsp.md):
  Hardware Abstraction Layer (HAL) subsystems, contract with the kernel,
  step-by-step procedures for adding a new CPU architecture and adding a new
  Board Support Package (BSP).
- [Power management](power-management.md):
  S0 low-power idle (S0ix), who decides what, entry and exit sequences,
  device suspension, and the `/dev/system` sleep interface; processor idle
  states; the thermal framework of `/dev/thermal` (sensors, fans, energy
  meters, the strategy, processor performance, passive cooling and the
  emergency stop) and `/usr/sbin/thermal`.

- [Desktop thread balancer](desktop-balancer.md):
  The optional kernel part that hints the scheduler which kind of core and
  which priority each user thread wants.

---

## 2. Graphics, Display & Desktop System

- [Graphics and Wayland architecture](graphics-and-wayland.md):
  zedBSD's GPU capability handle architecture (memory sharing without Linux
  `dma-buf`), the native `kl_gpu_buffer_v1` protocol, Vulkan Window System
  Integration (WSI), and `/usr/bin/wayland` compositor modes (`--session`,
  `--greeter`, `--testing`).
- [Intel xe GPU driver](intel-xe-gpu.md):
  The driver for Meteor Lake, Arrow Lake and Lunar Lake graphics: why it is
  separate from i915, GuC submission, the media GT, firmware, when a node is
  published, memory attributes and image layouts.
- [Session management and graphical login](session-management.md):
  The `sessiond` architecture, privilege separation (`_greeter`), desktop
  lifecycle, automatic login (`autologin`), and automatic text console fallback.
- [Keiland desktop environment](keiland.md):
  Purpose, layers, unified touch and desktop UI/UX, the stable `libkeiland` API,
  internal Wayland extensions, OS backends, and the titlebar.
- [Network Display architecture](network-display.md):
  UDP discovery, X25519 + HKDF-SHA256 + ChaCha20 + HMAC-SHA256 pairing,
  one-shot `sessiond`/`rdpd` attachment, and non-blocking virtual extended
  display rendering in `wayland`.
- [Script values in the browser's C code](browser-script-values.md):
  How C code in the browser engine holds JavaScript values so that the garbage
  collector can find and move them: registering, result slots, arrays, field
  writes and the forms to avoid.
- [The browser's JavaScript JIT](browser-jit.md): How a function of the browser
  engine comes to run as machine code, the contract between that code and the
  interpreter, the files, and the rules a change to the compiler must keep.
- [The browser's content codings](browser-content-coding.md): Which codings of a
  response body are offered to whom, the two places a body is decoded, the
  limits, and what happens to a damaged or cut one.
- [The browser's IndexedDB storage](browser-indexeddb.md): What the storage
  layer keeps through failures and power cuts, its records and the order they
  are written in, what it does with a record it cannot read, and its tests.
- [The browser's WebAssembly](browser-wasm.md): What the engine runs, how a
  module goes from bytes to a call, what scripts see of it, the streaming forms,
  the Content Security Policy and the limits.
- [The browser's Web Audio](browser-webaudio.md): The graph and its lock, the
  threads that compute, the way to the mixer, offline rendering, buffers and
  decoding.
- [The browser's images](browser-images.md): How a picture goes from the
  response to its pixels, the decode threads, which pixels are kept and let go,
  moving pictures, and drawing them smaller or larger.
- [The browser's style engine and shadow trees](browser-style.md): When a kept
  style engine is brought up to a document's changes and when it is made again,
  and the rules a change to it must keep.
- [The browser's layout](browser-layout.md): What a box is given, which layouts
  are kept and under which keys, when a height is definite, and how to check a
  change.
- [The browser's scrolls that move by themselves](browser-scroll.md): Who holds
  a scroll's place, how a smooth scroll moves, where `scroll-behavior` is read,
  and what stops one under way.
- [The browser's scroll-driven animations](browser-scroll-timeline.md): Where
  the scroll timelines live, when they are sampled and measured, and what a
  page without them pays.
- [Calendar](calendar.md):
  Calendar's standalone core library (time zones, recurrence, iCalendar
  preservation, event models and alarms) and desktop/sync boundaries.
- [Calculator](calculator.md):
  The calculator's layers, its decimal numbers, the expression as a list of
  items, and the history's file.
- [Mail](mail.md):
  The resident that talks to the mail services, the table of an account the
  window reads, and the records of messages and folders in it.

---

## 3. System Services & Media Subsystems

- [Networking architecture](networking.md):
  The three-tier network architecture: kernel network stack, the `networkd`
  automation daemon (managed LAN, managed WLAN, DHCPv4/v6, SLAAC, DNS), and
  the relationships between administrative tools (`/sbin/net`, `/sbin/ifconfig`,
  and `/sbin/wifi`).
- [Audio architecture and sound subsystem](audio.md):
  The `/usr/sbin/audiod` sound server, high-performance lock-free shared memory
  ring buffers (without socket PCM streaming), cache-line isolation, and how
  applications reach it through `libkeiland` and the Keiland compositor (a
  `libpulse` compatibility library is planned, not in the tree).
- [Media decoding](media-decoding.md):
  The order of `libmedia`'s hardware and software decoders, how a program asks
  what the hardware decodes, and which video codecs the browser takes.
- [Security design](security.md):
  Privilege boundaries, account administration through the set-user-ID
  `account-admin`, and the shared account core.
- [Security keys and account sign-in](passkey.md):
  `passkey`, `passkey-fido2`, `libpasskey`, `fidoctl` and the compositor's
  security key dialog: what works, the rules, and which of them a new program
  uses; the parts of the Secure PIN, which are not implemented yet.
- [External online accounts](online-accounts.md):
  The `accountd` daemon that keeps the users' online accounts and their
  secrets: its processes and users, what is protected, the sign-in and the
  tokens a program receives.
- [Online service synchronization](online-sync.md):
  The shared `libonline` store (`ol_db`), JSON helpers and synchronization
  building blocks used by external mail, calendar and cloud storage daemons.
- [Cloud storage synchronization](cloud-storage.md):
  Pure synchronization building blocks (`hash`, `names`, `ranges`, `item`),
  metadata serialization, naming rules, and host tests for `cloudsync`.
- [Remote Files](remote-files.md):
  Servers (SFTP, SMB) shown as folders of the home: the processes, the backend
  port and its errno table, names and URLs, and the node tree.
- [SMB client](smb-client.md):
  The SMB 2.1 and 3.x client that Remote Files uses: its shape without I/O,
  names on the wire, and keys, signatures and encryption.

---

## 4. Planned Architecture

- [μITRON-compatible real-time domain](muitron-rt-domain.md):
  Confirmed user-mode resident-ELF and explicit-MMIO direction, compatibility
  rationale, POSIX service bridge, and unresolved decisions.
