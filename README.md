zedBSD and Keiland
==================

Gonna change the way computing is, to reshape the way 8 billion are!

---

<div align="center">
  <img src="docs/imgs/screenshot0.png" alt="Screenshot 1" width="80%"><br>
  <hr>
  <img src="docs/imgs/screenshot1.png" alt="Screenshot 2" width="80%"><br>
  <hr>
  <img src="docs/imgs/screenshot2.png" alt="Screenshot 3" width="80%"><br>
  <hr>
  <img src="docs/imgs/screenshot3.png" alt="Screenshot 4" width="80%"><br>
</div><br>

---

`zedBSD` is an operating system written from scratch.  It is
intended to run on modern computers, including tablets and SBCs.

`Keiland` is a next-generation desktop environment, especially for
power-constrained computers with touch displays, but not limited to
them.

A web browser, mail, calendar, a file manager, photos, music, a PDF
viewer, a terminal, remote desktop and more come with the desktop, and you
can boot it today on a PC or a Raspberry Pi.  See
[Applications of the Keiland desktop](docs/applications.md).

Note that `zedBSD/Keiland` is production software for inhouse computer
chips.  It is also published under the zlib license, and runs on open
systems such as x86_64.

---

## Contents

- [What You Get](#what-you-get)
- [Current Status](#current-status)
- [Try zedBSD](#try-zedbsd)
- [Applications](#applications)
- [System Updates and Packages (sysinst)](#system-updates-and-packages-sysinst)
- [Ports](#ports)
- [Hardware Support](#hardware-support)
- [Keiland Desktop](#keiland-desktop)
- [Remote Desktop Server](#remote-desktop-server)
- [Keiland Desktop on Linux](#keiland-desktop-on-linux)
- [Keiland Desktop on FreeBSD](#keiland-desktop-on-freebsd)
- [Web Browser](#web-browser)
- [Design](#design)
- [In-kernel Direct Vulkan GPU Drivers](#in-kernel-direct-vulkan-gpu-drivers)
- [Written from Scratch](#written-from-scratch)
- [Why a New Stack?](#why-a-new-stack)
- [Toward UNIX Certification](#toward-unix-certification)
- [Open Hardware and Project Hardware](#open-hardware-and-project-hardware)
- [Building](#building)
- [Tree](#tree)
- [Cost Breakdown](#cost-breakdown)
- [AI Usage](#ai-usage)
- [License](#license)

---

## What You Get

- **zedBSD** — kernel, HAL, drivers, libc, and base userland.

- **Keiland** — Wayland compositor and client applications for
    touch. Extensions beyond existing compositors are added so input,
    display, and applications work as one system. The desktop also
    runs on Linux and FreeBSD.

- **Native RDP server** — sign in from any RDP client and get a new
    desktop session of your own, drawn by the GPU and sent as
    low-latency H.264 video.

- **Native Vulkan** — a GPU stack that does not sit on Linux DRM/KMS
    or Mesa, and does not use user-space drivers.

- **Disk images** — bootable zedBSD images with the Keiland desktop.

---

## Current Status

- Under UAT. (images are publicly available in GitHub Releases)
- Already features production-grade functionality and stability.

---

## Try zedBSD

You do not need to build from source to boot zedBSD.  Pre-built images are
published for real PCs and QEMU on the
[Releases](https://github.com/awemorris/zedBSD/releases) page.

### PC, Raspberry Pi, and Vision Five 2

Write a disk image to a USB stick or TF card, then boot from it.

Supported hardware:

- x86_64
    - CPU: Intel Core 6th to 14th gen
    - GPU: Intel iGPU, NVIDIA RTX 20+, AMD RDNA+
    - Wi-Fi: Intel AX211 and 8265, Realtek USB Wi-Fi
    - Bluetooth: USB Bluetooth
    - USB: USB 3.0, USB-C DisplayPort Alt Mode

- Raspberry Pi 4/5/500
    - GPU, USB, Wi-Fi, and Ethernet are supported
    - The Raspberry Pi 500 uses the Raspberry Pi 5 image
    - HDMI audio is not supported on the Raspberry Pi 5 and 500 yet
    - The onboard Bluetooth driver is still being debugged and will be merged soon

- Vision Five 2
    - GPU, USB, Ethernet

To install zedBSD on the disk of an x86_64 PC, start the **Installer**
application from the booted image.  See
[Boot, root storage and installation](docs/howto/boot-and-storage.md).

---

## Applications

These applications come with the desktop image.  They are on App Home,
the launcher of the desktop.

| Application     | Command       | What it does                                                          |
|-----------------|---------------|-----------------------------------------------------------------------|
| Files           | `files`       | File manager with favorites, trash, search, and large previews        |
| Browser         | `browser`     | Web browser on the project's own engine, `libbrowser`                 |
| Mail            | `mailer`      | Mail client for IMAP and SMTP accounts                                |
| Calendar        | `calendar`    | Month, week, and day views, repeating events, alerts                  |
| Phone           | `phone`       | Calls, messages, and contacts of a phone paired over Bluetooth        |
| Notes           | `notes`       | Handwritten notebook, and annotation of PDF files                     |
| Photos          | `photos`      | Photo library with albums, favorites, and a slideshow                 |
| Music           | `music`       | Music player for M4A, MP3, WAV, and FLAC files                        |
| Text Editor     | `textedit`    | Plain text editor                                                     |
| Terminal        | `terminal`    | Terminal emulator with tabs                                           |
| Calculator      | `calculator`  | Calculator that works out whole expressions                           |
| Image Viewer    | `imageview`   | Viewer for PNG, JPEG, and GIF images                                  |
| Video Player    | `videoplayer` | Player for MP4, MKV, WebM, and other video files                      |
| PDF Viewer      | `pdfviewer`   | PDF viewer with search, page thumbnails, and printing                 |
| Remote Desktop  | `rdp`         | RDP client for the desktop of another computer                        |
| Remote Files    | `remotefiles` | Shows the folders of SFTP and SMB servers in `~/Servers` (read-only)  |
| DisplaySync TV  | `dispsink`    | Makes this computer a display for another computer                    |
| System Monitor  | `monitor`     | CPU, GPU, memory, network, and disk activity                          |
| Settings        | `settings`    | Settings of the desktop and the computer                              |
| Installer       | `installer`   | Installs zedBSD on a disk                                             |

Every application has a manual page, such as `man files`.  What each one
does is in [Applications of the Keiland desktop](docs/applications.md).

---

## System Updates and Packages (sysinst)

`/sbin/sysinst` keeps the system up to date and manages added software.
The system has two parts, the kernel and the root file system
(`rootfs`), which come from the
[releases](https://github.com/awemorris/zedBSD/releases) of this
repository.  Packages come from the project's package repository.
Releases carry the upgrade files for x86_64 only; other machines can use
`sysinst` for packages.

Upgrading the system:

```sh
sysinst list -u               # what is installed, and what is new
sudo sysinst upgrade -n       # show what an upgrade would do
sudo sysinst upgrade          # upgrade the kernel, the rootfs, and the packages
sudo sysinst upgrade -p       # take the newest nightly build instead
sudo reboot
```

- Everything is downloaded and checked before the system is changed.
- An upgrade keeps edited configuration in `/etc`, and leaves `/var` and
  `/usr/local` alone.
- The previous kernel is kept as `/boot/vmunix.old`.  Hold the Alt key at
  the boot loader to start it once, or make it the default again with
  `sudo sysinst kernel previous`.

Managing packages:

```sh
sysinst search compiler       # look for a package
sudo sysinst install clang    # install a package and what it needs
sudo sysinst upgrade clang    # upgrade one package
sudo sysinst uninstall clang  # remove it
sysinst info clang            # describe an installed package
sysinst which /usr/local/bin/clang   # which package a file belongs to
sysinst verify                # check the installed files
```

Each package file is checked against the size and the SHA-256 in the
index of the repository.  The manual page is `man sysinst`.

---

## Ports

Third-party software is not part of the base system.  It is built from
the separate ports tree,
[zedBSD-ports](https://github.com/awemorris/zedBSD-ports), and installs
under `/usr/local`.

Packages built from it are published for `sysinst`.  For x86_64 these
include:

| Kind        | Packages                                                       |
|-------------|----------------------------------------------------------------|
| Desktop     | `chromium`                                                     |
| Editors     | `emacs` (terminal only)                                        |
| Development | `clang`, `libcxx`, `cmake`, `ninja`, `gperf`                   |
| Libraries   | `openssl`, `zlib`, `bzip2`, `xz`, `expat`, `libffi`, `pcre2`   |

Few packages are published for other architectures so far;
`sysinst search` shows what there is for yours.

The tree also holds ports that are not published as packages, such as
Git, Python, Perl, Ruby, Vim, PostgreSQL, nginx, and Samba.  A port is
built on zedBSD with the base system's `make`:

```sh
sudo sysinst install clang    # the base system has no compiler
cd archivers/zlib             # in a copy of the ports tree
make                          # fetch, check, build, and stage
sudo make install
```

The [README of the ports tree](https://github.com/awemorris/zedBSD-ports#readme)
describes cross building and how to write a port.

---

## Hardware Support

zedBSD and Keiland are already available and are currently being
polished for a production release.

Our current targets are the following:

Main targets:

| Name     | HAL CPU  | HAL BSP  | Vendor       | Board Name         | CPU Arch  | CPU Model        | GPU Arch         | GPU Model        |
|----------|----------|----------|--------------|--------------------|-----------|------------------|------------------|------------------|
| x86_64   | x86_64   | pcat     | Generic      | PC                 | x86_64    | Intel/AMD        | Intel/NVIDIA/AMD | Intel/NVIDIA/AMD |
| rpi5     | arm64    | rpi5     | Raspberry Pi | Raspberry Pi 5     | Armv8     | Arm Cortex-A76   | VideoCore        | VideoCore VII    |
| rpi4     | arm64    | rpi4     | Raspberry Pi | Raspberry Pi 4     | Armv8     | Arm Cortex-A72   | VideoCore        | VideoCore VI     |
| vf2      | riscv64  | vf2      | StarFive     | Vision Five 2      | RV64GC    | StarFive JH7110  | PowerVR Rogue    | IMG BXE-4-32 MC1 |
| mp1      | riscv64  | mp1      | author       | Moonphaser SoC mp1 | RV64G     | Sukuna RISC sk1  | GHCI 1.2         | Lumiere GPU ATG4 |

Retro and minor PC targets:

| Name         | HAL CPU  | HAL BSP    | Vendor                  | Board Name                  |
|--------------|----------|------------|-------------------------|-----------------------------|
| i686         | i686     | pcat       | -                       | PC/AT                       |
| i386         | i386     | pcat       | -                       | PC/AT                       |
| pc9821       | i386     | pc9821     | NEC                     | PC-9821V13/S5               |
| pc9801ns     | i386     | pc9801ns   | NEC                     | PC-9801NS/20                |
| macppc32     | ppc32    | mac99      | Apple                   | PowerBook G4                |
| macppc64     | ppc64    | macppc64   | Apple                   | PowerMac G5                 |
| power8       | ppc64    | pseries    | IBM                     | Power8 S814L                |
| zybo         | armv7    | zybo       | Digilent                | Zyzo Z7                     |
| sun4u        | sparcv9  | sun4u      | Sun Microsystems        | Sun Blade 150               |
| mac68k       | m68k     | mac68k     | Apple                   | Macintosh (68k)             |
| jz4770       | mips     | jz4770     | Ingenic                 | JZ4770 SoC                  |
| riscv32-virt | riscv32  | virt       | qemu                    | qemu                        |

Note that our retro and minor targets are for portability demonstration only.

Intel GPU drivers (i915 and xe) are tested on:

| Model              | GPU                    | GPU GEN              |
|--------------------|------------------------|----------------------|
| Core Ultra 5 228V  | Intel Arc 130V         | Xe2-LPG (Lunar Lake) |
| Core Ultra 5 135U  | Intel Graphics         | Xe-LPG (Meteor Lake) |
| Core i5 1235U      | Intel Iris Xe Graphics | Gen12 Xe-LP ADL      |
| Core i5 1135G7     | Intel Iris Xe Graphics | Gen12 Xe-LP TGL      |
| Core i5 8265U      | Intel UHD 620          | Gen9.5               |
| Core i5 7200U      | Intel HD 620           | Gen9.5               |

NVIDIA GPU driver is tested on:

| Model            | Architecture      |
|------------------|-------------------|
| GeForce RTX 2070 | Turing            |

AMD GPU driver is tested on:

| Model             | Architecture      |
|-------------------|-------------------|
| Radeon RX 5600 XT | RDNA              |

---

## Keiland Desktop

- The desktop server integrates Wayland, audio, Wi-Fi, Bluetooth, SMS,
  and image/video media management.

- The compositor supports Touch Mode (single app), Desktop Mode
  (multiple windows), and Game Mode (direct scanout).

- Users can seamlessly switch between modes via the touch UI/UX.

- The compositor integrates various on-screen keyboards and
  touch-oriented IMEs.

- A unified, immediate-mode UI toolkit is used for both touch and
  mouse inputs.

- GTK/Qt apps are also available via the standard Wayland protocol.

---

## Remote Desktop Server

RDP is a native part of the desktop, not an add-on that copies a
screen.  The server, `rdpd`, and the compositor are built to work
together.

- **A new session for each sign-in.**  A connection does not take over
  the desktop on the computer's display.  The user signs in with their
  account and gets a new desktop session, separate from the display
  and from the other remote sessions.

- **Drawn by the GPU, without a display.**  Each session has its own
  Wayland compositor, which runs headless and draws with Vulkan, up to
  3840x2160.

- **Hardware H.264.**  The compositor encodes its own output with the
  hardware encoder of the GPU, and `rdpd` sends the video to the client
  over TLS.  A software encoder takes over when there is no hardware
  encoder to use.

- **Low latency.**  The picture goes from the compositor to the encoder
  to the network, with no screen capture in between.

- **Made for terminal servers.**  Many users can work on one computer
  at the same time, each on their own desktop, from the RDP clients
  they already have.

Turn it on in Settings.  See `man rdpd`.

---

## Keiland Desktop on Linux

```sh
git clone https://github.com/awemorris/zedBSD.git
cd zedBSD
make -C apps/keiland/linux
sudo make -C apps/keiland/linux install
sudo make -C apps/keiland/linux install-session
```

`make -C apps/keiland/linux` first checks with the package manager (apt,
dnf/yum, or pacman) that the packages the build needs are
installed. When some are missing, it lists them and, on a terminal,
offers to install them with sudo; otherwise it prints the command and
stops. After a successful build, it offers to install Keiland
immediately, which makes the `install` step above
unnecessary. With `KEILAND_ASK=n`, it asks nothing and only
prints. The package names are in
[apps/keiland/linux/README.md](apps/keiland/linux/README.md).

`install-session` registers the Keiland session with GDM. Then restart
your display manager (e.g., GDM) and choose **Keiland** at the login screen.

To run Keiland manually, type:

```sh
/opt/keiland/bin/keiland-desktop
```

---

## Keiland Desktop on FreeBSD

```sh
git clone https://github.com/awemorris/zedBSD.git
cd zedBSD
gmake -C apps/keiland/freebsd
sudo gmake -C apps/keiland/freebsd install
```

The FreeBSD build needs GNU make (`gmake`). As on Linux,
`gmake -C apps/keiland/freebsd` checks the needed packages with
`pkg`, offers to install the missing ones, and offers to install
Keiland after a successful build
([apps/keiland/freebsd/README.md](apps/keiland/freebsd/README.md)).

To run Keiland manually, type:

```sh
/opt/keiland/bin/keiland-desktop
```

---

## Web Browser

zedBSD's libbrowser is being developed against WPT (Web Platform
Tests), with the behavior of Chrome's V8 and Blink engines serving as
the test oracle.  AI agents are run in a loop until the tests reach a
95% pass rate.

---

## Design

zedBSD adopts a layered architecture.

```
+----------------------------------------+
| Desktop Apps                           |
+----------------------------------------+
| Desktop Server (platform-neutral)      |
+----------------------------------------+
| Desktop HAL (OS-dependent)             |
+----------------------------------------+
| Base programs (/bin)                   |
+----------------------------------------+
| Base services (networkd, audiod, ...)  |
+----------------------------------------+
| Modern init (/sbin/init)               |
+----------------------------------------+
| Drivers                                |
+----------------------------------------+
| Kernel (platform-neutral)              |
+----------------------------------------+
| Kernel HAL (CPU + BSP)                 |
+----------------------------------------+
```

Within this design, a component accesses only components in the layer
directly below it and provides functionality exclusively to the layer
directly above it. Furthermore, dependencies between adjacent layers
are kept strictly one-to-one, preventing tangled cross-layer
interactions.

In the case of Linux desktops, the user environment is typically formed by
numerous components with small, focused responsibilities communicating with one
another. This represents a distributed object design, where the benefit lies in
each component having limited scope, making individual parts relatively easy to
develop. On the other hand, this inevitably creates complex many-to-many
relationships among components. In my view, while systems with
many-to-many relationships are straightforward to implement in isolation, they
often struggle with overall system integration, as seen in
microkernel-based operating systems.

zedBSD adopts a layered architecture to resolve these trade-offs and deliver a
tightly integrated, cohesive desktop experience directly at the OS level.

### /sbin/init

- `/sbin/init` reads `/etc/rc.conf` and controls system services.
- `/sbin/service` is a CLI client for `init` that also provides an interactive console mode.
- `/etc/rc.conf` is a YAML-like configuration file.

### /sbin/networkd

- `/sbin/networkd` reads `/etc/net.conf` and manages network configuration.
- `/sbin/net` is a Cisco/Juniper-style CLI client for `networkd`, featuring commands such as `commit confirmed`.
- `/sbin/ifconfig` provides generic network ioctl access.
- `/sbin/wifi` provides WiFi ioctl access.
- `/sbin/dhcpc` is a DHCP client

### /usr/sbin/audiod

- `/usr/sbin/audiod` is the audio server, featuring a zero-copy audio playback.
- Applications play sound through `libkeiland` (`kl_audio_*`) and the Keiland compositor, which pass each stream's shared-memory ring to `audiod`. A PulseAudio-compatible `libpulse` is planned but not in the tree.

### /usr/sbin/volumed

- `/usr/sbin/volumed` manages removable media.

### /usr/sbin/sessiond

- `/usr/sbin/sessiond` is the graphical login and privilege separation manager.
- It integrates with `/usr/sbin/passkey` to enable FIDO2-based login authentication.
- `/usr/bin/wayland` is designed to function as both a login screen and a graphical session.

---

## In-kernel Direct Vulkan GPU Drivers

GPU support is a native, direct Vulkan stack.  It does not require
Linux DRM/KMS or Mesa, and it does not use user-space drivers or
compilers.  Our JIT shader compiler is small and simple enough to fit
in the kernel.

**Syscall-level trust:** The driver inputs a SPIR-V byte array. The
pointer is validated just like arguments in a standard syscall, and
some bytecode checking. In Vulkan, there is no GLSL compiler inside
the stack. Developers have to precompile GLSL shaders into SPIR-V in
userland. In that compilation, the GLSL compiler already handles heavy
optimizer passes such as CSE. So the kernel compiler does just a
1-to-N opcode lowering with minimal template-based or peephole
optimizations. No dynamic graph rewrites or complex passes in ring 0.

**Hardware faults handled:** Bad shaders or infinite loops are caught
by the GPU watchdog timer. The driver resets the engine and bubbles
VK_ERROR_DEVICE_LOST back to the app.

**Supported GPUs:**

| Vendor         | IP                | Confirmed on            | Description                |
|----------------|-------------------|-------------------------|----------------------------|
| Imagination    | PowerVR           | StarFive Vision Five 2  | Desktop-optimized (60 fps) |
| Broadcom       | VideoCore VI/VII  | Raspberry Pi 4/5        | Desktop-optimized (60 fps) |
| Intel          | GEN9-12           | 6th to 12th Intel Core  | Desktop-optimized (60 fps) |
| Intel          | Xe2               | 1st to 2nd Core Ultra   | Desktop-optimized (60 fps) |
| NVIDIA         | Turing or later   | NVIDIA GeForce RTX 2070 | Desktop-optimized (60 fps) |
| AMD            | RDNA or later     | AMD Radeon RX 5600 XT   | Desktop-optimized (60 fps) |

**Is in-kernel compiler dangerous?:** No.  From my point of view,
"GPUs need heavy compilers to be fast" and "compilers must stay in
userland for safety" are just Mesa narratives defending the Linux
stack.  Our working codebase proves neither is true, at least for the
60-fps desktop.  Other OSes spent 20 years struggling to port the
massive DRI/KMS architecture just to keep up.  In hindsight, wasn't
that gap largely the result of the Linux camp successfully convincing
everyone that their complex model was the only choice?

---

## Written from Scratch

zedBSD consists of a kernel and base system designed to conform to
POSIX.1-2024.  It also ships with `Keiland`, a Wayland-based desktop
environment that unifies the classic mouse UI/UX and a futuristic
touch UI/UX.

The kernel is not derived from existing \*BSD source code.  It has its
own HAL, an advanced portability layer.

Keiland's desktop server is a Wayland compositor that adds many
extensions that existing compositors do not have, so the display,
input, and apps can behave as one machine rather than as a set of
loosely coupled clients.

The GPU stack on zedBSD is also written from scratch.  It has a
native, direct Vulkan path, not Linux DRM/KMS or Mesa.  That said, the
desktop is not locked to this kernel: Keiland is also ported to Linux
and FreeBSD.

The kernel, drivers, libc, and desktop are developed together so that
hardware and software can ship as one product: tablets, phones, and PCs
designed by the same person who directs the OS.

Everything that runs on open hardware stays free to use.  Features
that need the project's own hardware are still published as open
source but run only on that hardware.

---

## Why a New Stack?

Two objections often come up: why not use the existing open-source
operating-system ecosystem, and isn't a Wayland compositor written here merely
freeloading on that work?

The first reason is the license of the operating system itself. A distribution
assembled from the usual kernel, libc, desktop, and applications carries a large
set of licenses. Tracking that set is a core job of a project such as Debian. By
contrast, zedBSD, the base userland, the libraries, Keiland, and the
applications written for this system are all under the zlib License, giving the
operating system a single license. Optional third-party packages under `/usr`
can still carry their own licenses; they are not part of that single-license
base.

The second reason is who can change the stack. On Linux, the kernel, libc,
desktop, and applications are developed by separate organizations. A change that
spans all of those layers is slow, and sometimes impossible, to land as one
piece of work. Here, those layers are under unified direction. A workload can be
tuned by changing the kernel, the library, the compositor, and the application
together.

Keiland implements the Wayland specification and adds extensions that existing
compositors do not have. The specification is merely the interface. The
compositor, its extensions, and the clients are written specifically for this
system so the display stack can evolve with the rest of the OS. That is a
reimplementation, not a repackaging of an existing compositor.

The new kernel is not a wall. Keiland has been ported so the desktop also runs
on Linux and FreeBSD. The work is published under the zlib License for that very
purpose: take it, ship it, and build on it. The point of this open-hardware
system is open innovation, not a requirement that every user boot zedBSD.

Furthermore, Keiland effectively acts as a secondary OS, much like OPENSTEP
did. The Keiland desktop server features original Wayland extensions that
integrate audio access, Wi-Fi/LAN and Bluetooth settings, a picture/video media
library, calls and SMS via Bluetooth-connected smartphones or modems, an
on-screen keyboard, predictive conversion for IMEs, user account management, and
FIDO2 security. Because all of these are implemented within the Keiland backend,
Keiland can be ported to any OS simply by implementing an OS backend. Moreover,
since Keiland applications depend only on `libkeiland`, they can even be ported
to Windows using `libkeiland.dll`.

Although the Keiland desktop server uses the Wayland protocol as its front-end
API and Vulkan WSI for its backend, it is actually a "desktop OS server" and a
"desktop app toolkit" rather than just a Wayland compositor. This is much like
how Windows and macOS work, and it is something Linux lacks.

---

## Toward UNIX Certification

zedBSD aims to become a commercial `UNIX` in the line of macOS and
Solaris: an operating system made for newly designed, cutting-edge
computers and changing "the way computing works."  It is written to
conform to `POSIX.1-2024` but is not yet a certified UNIX system.
Conformance will continue to improve, and UNIX certification from `The
Open Group` is a goal.  (`UNIX` is a registered trademark of `The Open
Group`.)

---

## Open Hardware and Project Hardware

Code that runs on commercially available hardware (PCs, Raspberry Pi
series, and other SBCs) is free for anyone to build and use.  That
includes commercial use, modification, and redistribution under the
[zlib License](LICENSE).  Buying project hardware is not required to
use that part of the system, and that split is meant to stay.

Some features can only be realized on hardware designed by this
project.  Those features are still published as source, under the same
license.  They are not a closed edition.  They depend on that
hardware, so they do not run on a generic PC or Raspberry Pi.  The
sold product is the computer, not a paid OS license.

zedBSD stays under zlib as its long-term license.  Improvements to the
open-hardware system stay freely usable.

Our hardware projects:
- [Lumiere GPU](https://github.com/awemorris/lumiere-gpu)
- [Sukuna RISC](https://github.com/awemorris/sukuna-risc)

My goal is to provide $50 tablets and $30 SBCs to resource-limited
areas to help achieve things like more efficient food production and
lower transportation costs through autonomous driving.

Of course, I'd love to provide the kind of high-end laptops that geeks
swear by as well!

---

## Building

Host prerequisites, the firmware licenses, and the image layout are in
the [build guide](docs/howto/build-from-source.md).  `PLATFORM=` names the
target: `x86_64` (the default), `rpi5`, `rpi4`, `vf2`, and the other
`mk/platform-*` directories.  For the Raspberry Pi 5 and the Raspberry Pi
500:

```sh
make PLATFORM=rpi5 toolchain-cached   # prebuilt LLVM (x86_64 Linux)
make PLATFORM=rpi5 sysroot            # libc and headers
make PLATFORM=rpi5 firmware-licenses  # read and accept the firmware licenses
make PLATFORM=rpi5 -j8 disk           # build/rpi5/hdd-image.img
```

Other targets: `vmunix` (the kernel), `userland`, `rootfs`, `bootloader`,
`toolchain` (LLVM built from source) and `help`.

---

## Tree

| Directory            | Description                                      |
|----------------------|--------------------------------------------------|
| `include/`           | Public HAL, kernel, and user ABI interfaces      |
| `src/hal/`           | Architecture HALs and board support              |
| `src/kern/`          | Platform-neutral kernel                          |
| `src/drivers/`       | Device and bus drivers                           |
| `src/libc/`          | zedBSD libc                                      |
| `bootloader/`        | Boot loaders                                     |
| `userland/base/`     | Base programs and libraries (`/bin`, `/lib`)     |
| `userland/desktop/`  | Keiland programs                                 |
| `userland/x11/`      | X11 programs and libraries                       |
| `userland/firmware/` | Optional per-device firmware packages            |
| `apps/`              | Keiland and its applications on other systems    |
| `mk/`                | Build rules, one directory per platform          |
| `docs/`              | Architecture, specifications, and guides         |
| `tests/`             | Tests                                            |

---

## Cost Breakdown

The following is our initial cost estimate:

| Item                                  | Initial Cost       | Per-unit Royalty @100 | Per-unit Royalty @1000 | Per-unit Royalty @10000 |
|---------------------------------------|--------------------|-----------------------|------------------------|-------------------------|
| UNIX® Certification (The Open Group) | $13,300 (50% off?) | $0                    | $0                     | $0                      |
| H.264 (Via LA)                        | $0                 | $0                    | $0                     | $0                      |
| AAC                                   | $0                 | $1                    | $1                     | $1                      |
| Bluetooth (Bluetooth SIG)             | $30,000            | $0                    | $0                     | $0                      |
| Commercial Fonts                      | $5,000             | $10                   | $10                    | $10                     |
| Crypto Export Administration          | $3,300             | $0                    | $0                     | $0                      |

So, the total initial cost is around $45,000.
(The UNIX certification is 50% off, based on our software volume tier.)

Estimated price per copy by lot size:

| Lot                | Price per copy | 
|--------------------|----------------|
| Starting at 1000   | $56            |
| Starting at 10000  | $16            |
| Starting at 100000 | $12            |

Even without the UNIX and Bluetooth licenses, the price at 10,000
units wouldn't change much.

| Lot                | Price per copy |
|--------------------|----------------|
| Starting at 1000   | $25            |
| Starting at 10000  | $13            |
| Starting at 100000 | $12            |

Targeting an initial release of **10,000 copies** puts our effective
cost at around $16, allowing a retail price of **$20–$30 per copy**,
which is highly competitive and reasonable.

**Conclusion:**
To cover the initial costs, I would need to fund this project through crowdfunding by securing either:
- **~10,000 backers at $5 each**, or
- **~1,000 backers at $50 each**.

---

## AI Usage

Both zedBSD and Keiland Desktop are
architected and directed
by a solo developer and implemented via AI coding agents.

Please note that the author is an enterprise systems architect who
typically directs teams rather than writing code manually.  The same
architectural leadership is applied to AI agents, so this project is
systematically engineered.  Please do not call it "vibe-coded."

Debugging is powered by an advanced Vision-Language Model loop that
monitors the target screen via a camera, alongside serial and SSH
console output.  In addition, the board's power is routed through a
SwitchBot smart plug, allowing the AI to autonomously reboot the
device via API after deploying a new kernel over SCP.

This project is not a clone of any existing OS.  Every layer,
including the desktop, is engineered from the ground up.

---

## License

zedBSD and Keiland Desktop are distributed under the zlib License. See
[LICENSE](LICENSE). The license is not a placeholder for a later
proprietary release. The system is meant to stay published under zlib,
including features that run only on project hardware. What runs on
open hardware PCs, Raspberry Pi, and the other public targets stays
free for anyone to use while conformance work, including a future UNIX
certification, continues.
