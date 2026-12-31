# Build zedBSD from source

Status: how-to; building a disk image with the top-level `Makefile` and `mk/`.

This guide builds a zedBSD disk image from a source checkout.  Commands are
run from the repository root.  The Raspberry Pi 5 is used as the example; for
another machine, change the name after `PLATFORM=`.

In short:

```sh
make PLATFORM=rpi5 toolchain-cached   # prebuilt LLVM (x86_64 Linux)
make PLATFORM=rpi5 sysroot            # libc and headers
make PLATFORM=rpi5 firmware-licenses  # read and accept the firmware licenses
make PLATFORM=rpi5 -j8 disk           # build/rpi5/hdd-image.img
```

## 1. Host prerequisites

The build runs on a POSIX-like host.  The prebuilt LLVM of section 3 is for
x86_64 Linux with glibc 2.38 or later and `libxml2.so.2`; Ubuntu 24.04 has
both.  The host needs:

- GNU Make, a host C and C++ compiler, CMake, `patch`, `curl`, `tar`, `gzip`,
  `xz`, `sha256sum`, a POSIX shell and Git;
- Python 3 at `/usr/bin/python3` (give `PYTHON=` to use another one);
- `mtools` (`mformat`, `mcopy`, `mmd`) for the FAT partitions of the images;
- `dtc`, the device tree compiler, for the `mp1` platform;
- a network connection for the first build, which downloads the toolchain,
  sources and firmware;
- enough free space for `build/`.

The automated build of the repository runs on Ubuntu 24.04 and installs:

```sh
sudo apt-get install build-essential cmake curl device-tree-compiler \
  dosfstools e2fsprogs git grub-common gzip mtools nasm ninja-build patch \
  python3 xz-utils
```

The build installs nothing on the host: the toolchain, the downloaded files
and the outputs stay inside the source tree, mostly below `build/`.

## 2. Choose the platform

`PLATFORM=` names the machine to build for.  Each name has a directory
`mk/platform-<name>/`.

| `PLATFORM` | Machine |
| --- | --- |
| `x86_64` (the default) | PC, x86_64 |
| `rpi5` | Raspberry Pi 5 and Raspberry Pi 500 |
| `rpi4` | Raspberry Pi 4 |
| `vf2` | VisionFive 2 (RISC-V) |
| `mp1` | Moonphaser mp1 SoC (RISC-V) |
| `i386` | PC/AT, i386 |
| `pc9821` | PC-9821 |
| `pc9801ns` | PC-9801NS |
| `macppc32` | 32-bit PowerPC Mac ([how to boot it](powermac-boot.md)) |
| `macppc64` | 64-bit PowerPC Mac |
| `mac68k` | 68040 Macintosh ([how to boot it](mac68k-boot.md)) |

The automated build covers `x86_64`, `rpi4`, `rpi5`, `vf2`, `macppc32`,
`pc9821` and `pc9801ns`.

The output of a platform goes to `build/<platform>/`.

### Settings

The file `config.mk` at the top of the tree sets the default platform,
`x86_64`.  `PLATFORM=` on the command line overrides it.

Each platform's `mk/platform-<name>/defaults.mk` chooses its drivers and
programs, and `mk/config.mk` lists the settings with their descriptions.  To
change one, give it on the command line (`CONFIG_GRAPHICAL_LOGIN=n`) or add
it to `config.mk`.  To keep your settings in another file, give
`CONFIGMK=<file>`; that file is then read instead of `config.mk`.

For `x86_64`, `VARIANT=` chooses how the image boots: `uefi` (the default),
`bios` or `hybrid` (both).

## 3. Install the toolchain

On an x86_64 Linux host, install the prebuilt LLVM below `build/llvm/`:

```sh
make PLATFORM=rpi5 toolchain-cached
```

It downloads the archive named in `mk/toolchain-llvm/version.mk` to
`build/releases/`, checks its SHA-256 and unpacks it.  It does nothing when
that archive is already installed, and replaces any other `build/llvm/`,
including one built from source.  All platforms that use LLVM share
`build/llvm/`.

On another host, or to build LLVM yourself, run
`make PLATFORM=rpi5 toolchain` instead.  It builds LLVM from the official
source with the zedBSD patches in `mk/toolchain-llvm/patches/`, and takes much
longer.  A later target builds LLVM this way by itself when `build/llvm/` is
empty.

Two platforms differ:

- `mac68k` is built with GCC and binutils.  `toolchain-cached` and `toolchain`
  work the same way and install into `build/gcc/`.
- `macppc64` has no `toolchain-cached` target.  Run it for another LLVM
  platform, such as `macppc32`, or use `toolchain`.

## 4. Build the sysroot

The C library and the headers that the kernel and the programs are compiled
against:

```sh
make PLATFORM=rpi5 sysroot
```

The result is `build/<platform>/sysroot/`.  The later targets build it first
when it is missing or out of date.

## 5. Accept the firmware licenses

Many platforms need firmware that is not part of zedBSD and carries its own
license: for example GPU, Wi-Fi and Bluetooth firmware on a PC, or the boot
device trees and the Wi-Fi firmware of the Raspberry Pi 5.  Each file is
fetched, checked against its recorded size and SHA-256, and used only after
you have accepted its license.  Do this before the build, since a parallel
build cannot ask:

```sh
make PLATFORM=rpi5 firmware-licenses
```

Each license is shown in full and asked about once; the answer is kept in
`build/sources/firmware/<package>/license-accepted`.  Answering no stops the
build.  `yes | make PLATFORM=rpi5 firmware-licenses` accepts every license
without your reading it; use it only when you have read them.

## 6. Build the image

```sh
make PLATFORM=rpi5 -j8 disk
```

`disk` (also the default target) builds the kernel, the programs, the root
file system, the firmware and the boot files, then the image
`build/<platform>/hdd-image.img`.

For the Raspberry Pi 5 the image is an MBR disk.  Its FAT32 partition holds
`config.txt`, `cmdline.txt`, `vmunix`, the device trees of the Pi 5 and the Pi
500 and their license; the UFS root and swap partitions follow.  Write it to a
microSD card (replace `/dev/sdX` with the card, not a disk you use):

```sh
sudo dd if=build/rpi5/hdd-image.img of=/dev/sdX bs=4096k conv=fsync
```

The sizes of the root file system and of the swap can be changed, in MiB, with
`ROOT_MIB=` and `SWAP_MIB=`.

Narrower targets:

```sh
make PLATFORM=rpi5 vmunix      # the kernel, build/rpi5/vmunix
make PLATFORM=rpi5 userland    # the programs
make PLATFORM=rpi5 rootfs      # the root file system tree
make PLATFORM=rpi5 bootloader  # the boot files
```

`make help` shows the main targets.  Tools that run their own parallel builds,
such as CMake, use the number given with `-j`; without it, the number of
processors, at most 16.  `BUILD_JOBS=` sets it directly.

The [build system guide](../../mk/README.md) explains the targets and the
files in `mk/`.

## 7. Diagnostics

- `PLATFORM is not set`: the configuration file does not set `PLATFORM`.  Give
  `PLATFORM=` on the command line.
- `No rule to make target 'mk/platform-<name>/Makefile'`: there is no platform
  of that name (section 2).
- `No rule to make target 'toolchain-cached-platform'`: the platform has no
  prebuilt toolchain target (section 3).
- The build starts compiling LLVM: `build/llvm/` is empty.  Stop it and run
  `toolchain-cached` (section 3).
- `rpi5-boot-firmware: cache must contain exactly 4 entries`: a directory in
  `build/sources/firmware/rpi5-boot/` does not hold the four files.  Remove
  that directory and build again.
- A firmware license was declined: run `firmware-licenses` again and accept
  it.
