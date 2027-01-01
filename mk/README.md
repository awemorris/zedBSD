# mk/ build system guide

Status: current

This guide is for people reading the zedBSD build system for the first time. It explains what the top-level
`Makefile` and the files under `mk/` are for, the order in which they are read, and how the platforms differ.
For the design background, see [HAL and BSP Architecture](../docs/architecture/hal-and-bsp.md). For build
procedures, see [build-from-source](../docs/howto/build-from-source.md).

## 1. Overview

The build is a sequence of stages. The stage names are the same as the targets of the top-level `Makefile`.

```
disk      <- vmunix  rootfs  firmware  bootloader
rootfs    <- vmunix  userland
vmunix    <- sysroot
userland  <- sysroot
sysroot   <- libc
libc      <- toolchain
bootloader <- firmware <- toolchain
```

(`A <- B` means "B is built before A". Read from top to bottom, the flow is `toolchain` -> `libc` -> `sysroot` ->
`vmunix` and `userland` -> `rootfs` -> `disk`.)

- `toolchain` prepares the compiler (LLVM; there is also a GCC definition for platforms that use GCC).
- `libc` builds the C library, the crt files and the compiler runtime. `sysroot` gathers them and the headers into
  `build/<platform>/sysroot`.
- `vmunix` builds the kernel, `userland` builds the userland packages, `rootfs` builds the root directory tree,
  and `disk` builds a bootable disk image (`hdd-image.img`).
- `firmware` fetches the firmware and device trees a platform needs, and `bootloader` builds the files used for booting.

The work is divided into three layers.

| Layer | Location | Role |
|---|---|---|
| Top | `Makefile` | Only the ordering of targets and calling the per-platform make. |
| Common | `mk/*.mk` | Definitions that do not depend on the platform: options, the kernel source list, the libc source list, rootfs assembly, the userland package rules, and so on. |
| Platform | `mk/platform-<platform>/` | One file per stage (`libc.mk`, `vmunix.mk`, and so on), and a `Makefile` that reads them in order. |

When the top-level `Makefile` receives a stage target, it runs the platform `Makefile` as a separate make with
`make -f mk/platform-<platform>/Makefile <stage>-platform` (for `userland` only, the target is `programs`). The working
directory is always the repository root, so paths inside `mk/` are written relative to the root.

## 2. The top-level `Makefile`

### 2.1 Invocation and variables

```sh
make PLATFORM=x86_64 toolchain-cached     # fetch and use a prebuilt LLVM
make PLATFORM=x86_64 -j4 disk             # build everything, up to the disk image
make PLATFORM=rpi5 BUILD=build/try1 vmunix
```

| Variable | How it is determined |
|---|---|
| `CONFIGMK` | Defaults to `config.mk` in the root. It can be changed with `make CONFIGMK=<other file>`. The top-level `Makefile` `include`s it. |
| `PLATFORM` | The name is the `<platform>` part of `mk/platform-<platform>/`. The root `config.mk` sets a default (`x86_64`), and `PLATFORM=` on the command line takes precedence. If it is empty, make prints a list and stops (the list does not include every platform: `macppc32`, `macppc64` and `mac68k` are not in it). |
| `ARCHITECTURE`, `BOARD`, `VARIANT` | Defaults in the root `config.mk`. The top-level `Makefile` does not include the platform's `defaults.mk`; the architecture and the board it prints, and the `cross-env` triple of `mk/cross-env.mk`, come from the `override ARCHITECTURE` and `override BOARD` lines of `mk/platform-$(PLATFORM)/defaults.mk`, falling back to `ARCHITECTURE` and `BOARD` of the config file or the command line. Inside the platform make, the `override` lines in `defaults.mk` take precedence for `ARCHITECTURE` and `BOARD`. |
| `BUILD` | `build/$(PLATFORM)`, or `build/$(PLATFORM)-zcc` when `USERLAND_TOOLCHAIN=zcc`. It can be changed with `BUILD=` on the command line, and is passed to the platform make as an absolute path. |
| `USERLAND_TOOLCHAIN` | `llvm` (the default) or `zcc`; any other value stops make with an error. It chooses the commands that build libc, the sysroot and the userland programs (Section 5.3). It is passed to the platform make only when it is not `llvm`. |
| `KERNEL_TOOLCHAIN` | `llvm` (the default) or `zcc`; any other value, an empty one too, stops make with an error. It chooses the compiler of the kernel, whatever `USERLAND_TOOLCHAIN` is (Section 5.3). It is passed to the platform make only when it is not `llvm`. |
| `VERSION`, `KERNEL_LTO`, `HOST_CC`, `HOST_CXX`, `PYTHON` | Defaults are set in the top-level `Makefile` and passed on unchanged to the platform make. `KERNEL_LTO` is one of `full`, `thin` or `none` (checked by `llvm.mk`). |

The top-level `Makefile` also builds `ZEDBSD_BUILD_ID` (the short git commit and the date). Before the `vmunix` stage it
writes `$(BUILD)/gen/kern-build-id.h` and copies it to the header location in the sysroot (replacing the file only when
its contents change). `MAKEFLAGS += -r` and `.SUFFIXES:` disable make's built-in rules.

The variables passed to the platform make (`EXPORT_LIST`) are `BUILD` (absolute), `ZEDBSD_CONFIGMK` (the absolute path of
`CONFIGMK`), `HOST_CC`, `HOST_CXX`, `PYTHON`, `VERSION`, `KERNEL_LTO`, `TOPLEVEL_BUILD`, `USERLAND_TOOLCHAIN` and `KERNEL_TOOLCHAIN` (the last two only when they are not `llvm`). Variables given on the
command line (`PLATFORM=`, `CONFIG_X=y`, and so on) also reach the platform make through make's own mechanism.

### 2.2 Targets

| Target | Prerequisite | Target run in the platform make |
|---|---|---|
| `all`, `world` | `disk` | (same as `disk`) |
| `help` | none | (printed by the top-level `Makefile`; lists only some targets: `world`, `toolchain`, `vmunix`, `userland` and `disk`) |
| `toolchain` | none | `toolchain-platform` (LLVM, or zcc when `USERLAND_TOOLCHAIN=zcc`) |
| `toolchain-cached` | none | `toolchain-cached-platform` (fetch a prebuilt toolchain) |
| `toolchain-zcc` | none | `toolchain-platform-zcc` (build zedBSD's own cc and binary tools for the host; x86_64, vf2, mp1, rpi4 and rpi5) |
| `firmware` | `toolchain` | `firmware-platform` |
| `firmware-licenses`, `firmware-licenses-pending` | none | `firmware-licenses-platform`, `firmware-licenses-pending-platform` (the latter is defined only by `rpi4` and `rpi5`, each depending on its own board's `*-boot-firmware-license-pending` target) |
| `bootloader` | `firmware` | `bootloader-platform` |
| `libc` | `toolchain` | `libc-platform` |
| `sysroot` | `libc` | `sysroot-platform` |
| `vmunix` | `sysroot` (and `toolchain-llvm` when `USERLAND_TOOLCHAIN=zcc`) | `vmunix-platform` |
| `userland` | `sysroot` (and `toolchain-zcc` when `USERLAND_TOOLCHAIN=zcc`) | `programs` (`mk/userland.mk`) |
| `rootfs` | `vmunix`, `userland` | `rootfs-platform` |
| `disk` | `vmunix`, `rootfs`, `firmware`, `bootloader` | `image-platform` |

`bootloader` depends on `firmware` because, on some platforms, the bootloader files are taken from the firmware cache,
and two makes must not fill that cache at the same time.

The order of `include` is: `config.mk` (`CONFIGMK`), the stage targets, then `mk/cross-env.mk`. The targets of
`cross-env.mk` are described in Section 3.2.

For what each stage builds, and what happens on a platform that has no file for a stage, see Section 4.

## 3. `mk/*.mk`

| File | Role | Read by |
|---|---|---|
| `config.mk` | The list of options and their default values | platform `Makefile`s, `userland.mk` |
| `test-config.mk` | Options for tests | the end of `config.mk` |
| `kernel.mk` | Kernel source and define lists, depending on the options | platform `vmunix.mk`, `userland.mk` |
| `test-kernel.mk` | Kernel defines and sources for tests and debugging | the end of `kernel.mk` |
| `libc.mk` | The libc and libm source lists | platform `libc.mk` |
| `userland.mk` | Selection of userland packages and the build rules (`programs`) | platform `programs.mk` |
| `rootfs.mk` | Rules for assembling the root tree | platform `rootfs.mk` |
| `tracking.mk` | Tracking of when objects must be rebuilt | the platform `Makefile` (last) |
| `toolchain.mk` | Reads both the LLVM and GCC definitions and selects the fetch target | the `Makefile`s of `platform-macppc32` and `platform-macppc64` (`platform-mac68k` reads `toolchain-gcc/gcc.mk` directly) |
| `build-jobs.mk` | The number of jobs allowed to nested build tools | the toolchain mk files, `platform-vf2/libc.mk`, `userland/base/noct/Makefile` |
| `cross-env.mk` | A cross environment for building third-party software | the top-level `Makefile`, `userland.mk` |

### 3.1 Options and the kernel

**`config.mk`** is the list of selectable items (`CONFIG_*`). Each item has the following form, and every one sets its
default with `?=` (mostly `n`). The sections are, in order: Boot, Bus, Storage, Network, Graphics, Audio, Input, USB,
Bluetooth, Thermal, Scheduling, Camera, Smart Card, ACPI, I2C/SPI/GPIO, Debug, Tests and Userland Programs.

```make
# [NVMe driver]
#  - Description: Enable NVMe driver.
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_NVME            ?= n
```

At the start are `PLATFORM`, `ARCHITECTURE`, `BOARD` and `VARIANT` (empty by default). At the end are
`CONFIG_USERLAND_PROGRAMS` (the names of the packages to include), `CONFIG_USERLAND_STATIC` and
`CONFIG_USERLAND_SINGLEBINARY`. The per-platform defaults are set by each platform's `defaults.mk` (Section 4).

**`test-config.mk`** holds the options for kernel test features (`CONFIG_KERNEL_TEST_CHECKPOINTS`,
`CONFIG_INPUT_TEST_INJECT` and so on). It is `include`d from the "Tests" section of `config.mk`.
It holds only the defaults (`?= n`); the `-D` flags and sources for these options belong in `test-kernel.mk`, because `test-config.mk` is read before the user's `ZEDBSD_CONFIGMK`.

**`kernel.mk`** builds the kernel source list. It proceeds as follows.

1. `KERN_CPPFLAGS := -DKERN_VERSION=...`, and `KERN_SOURCES`, the sources that are always included (the core of
   `src/kern/` and `src/drivers/generic/`).
2. The initial value of `KERN_MANPAGES` (the names of the device manual pages).
3. One section per option. Each has a `# [name]` comment and is wrapped in `ifneq ($(filter y,$(CONFIG_X)),)`, with
   `KERN_CPPFLAGS += -DCONFIG_X=1`, `KERN_SOURCES += ...` and `KERN_MANPAGES += ...` inside.
4. At the end, the defines for `CONFIG_KERN_SMALL_MEMORY` and `CONFIG_BUF_CACHE_KIB`, and the `include` of
   `test-kernel.mk`.

`ZEDBSD_KERNEL_MK_INCLUDED` prevents a double include, because both the platform `vmunix.mk` and `userland.mk` (which
needs `KERN_MANPAGES`) read the file. After reading `kernel.mk`, the platform
`vmunix.mk` rebuilds `KERN_CPPFLAGS` with `:=` and takes in `$(KERN_CPPFLAGS)` (the part `kernel.mk` built) inside it.

**`test-kernel.mk`** adds defines and sources for tests and debugging (the PC/AT serial mirror, the RPi serial console,
the options of `test-config.mk`, and so on). It is read by `kernel.mk`.

### 3.2 The toolchain and build helpers

**`toolchain.mk`** reads `toolchain-llvm/llvm.mk`, `toolchain-gcc/gcc.mk` and `toolchain-zcc/zcc.mk`. It sets `toolchain-cached` to
`toolchain-gcc-cached` if `PLATFORM_TOOLCHAIN` is `gcc`, and to `toolchain-llvm-cached` otherwise. Currently only the
`Makefile`s of `platform-macppc32` and `platform-macppc64` read it; `platform-mac68k` reads `gcc.mk` directly, and the
other platforms read `llvm.mk` directly. `platform-macppc64` does not define `toolchain-cached-platform`, so
`toolchain-cached` does not work for that platform.

**`build-jobs.mk`** decides in one place how many jobs nested build tools (such as cmake, which chooses its own
parallelism) may use. `BUILD_JOBS` is the number given with the caller's `-j` if there is one; otherwise it is the
smaller of the machine's core count and 16. `BUILD_LINK_JOBS` is one eighth of `BUILD_JOBS` (at least 1), for linking
large C++ programs. The caller may also set it explicitly, as in `make BUILD_JOBS=8 toolchain`.

**`cross-env.mk`** is an entry point for people who build third-party software. `make cross-env` writes the following to
`$(BUILD)/cross/` after the sysroot is built.

| File | Contents |
|---|---|
| `environment.sh` | A file that sets `CC`, `CXX`, `AR`, `PKG_CONFIG` and so on |
| `bin/zedbsd-*` | Compiler and tool wrappers that add the target, sysroot and link conventions |
| `zedbsd.cmake` (and `zedbsd.cache`) | A CMake toolchain file |
| `zedbsd-zcc.cmake` | A CMake toolchain file for zcc, on x86_64, arm64 and riscv64 (see below) |
| `cmake/` | What the two toolchain files tell CMake about zedBSD and zcc |
| `meson-cross.ini` (and `meson-native.ini`) | A Meson cross file |
| `lib/` | The shared libraries programs link against (`libc.so`, and `libutil.so` on some architectures) |

The wrappers are generated by `mk/tools/gen-cross-toolchain.sh` and the Meson files by `mk/tools/gen-meson-cross.sh`.
The target triple is decided by `ARCHITECTURE` (`x86_64-unknown-zedbsd`, `i386-unknown-zedbsd`,
`aarch64-unknown-zedbsd`, `riscv64-unknown-zedbsd` and `armv7-unknown-zedbsd-eabihf`). The CPU and floating-point flags come from the platform's `ZCC_DEFAULT_TARGET_FLAGS`
(without `--target`), because the i386-family platforms share one triple. `userland.mk` also reads this
file, and the ports tree uses the same cross environment.

`zedbsd.cmake` compiles with clang. `zedbsd-zcc.cmake` compiles C and assembler files with zcc, the C compiler of this
tree, and C++ files with clang. It uses the host's zcc in `build/zcc`, which `make toolchain-zcc` builds, and the sysroot
of the platform, and is chosen on CMake's command line:

```sh
make toolchain-zcc
make cross-env
cmake -S SOURCE -B OUTPUT -DCMAKE_TOOLCHAIN_FILE="$PWD/build/x86_64/cross/zedbsd-zcc.cmake"
```

CMake calls the compiler `ZCC`. A CMake that does not know that name works too, because the files in `cmake/` describe
the compiler.

The Keiland desktop's Linux and FreeBSD builds are not part of the zedBSD build: they are
`apps/keiland/linux/Makefile` and `apps/keiland/freebsd/Makefile` (`mk/tools/keiland-prerequisites.sh` checks whether the
host's packages are sufficient).

### 3.3 libc, userland, rootfs and tracking

**`libc.mk`** has the libc source list (`LIBC_SOURCES`) and the libm lists (`LIBM_SOURCES`, `LIBM_HEADERS`). The compile
rules, flags and crt rules are in each platform's `libc.mk`. The compiler runtime sources come from the LLVM source
tree, so the rule that waits for that tree to be extracted is here as well.

**`userland.mk`** selects userland packages (each a directory with a Makefile) and builds them.

- The configuration is read in the order `config.mk`, the platform's `defaults.mk`, then `ZEDBSD_CONFIGMK`.
  `sh init cron getty syslogd networkd mount fsck sysctl net ifconfig route dhcpc` are always added to
  `CONFIG_USERLAND_PROGRAMS`. If `CONFIG_USERLAND_SINGLEBINARY` is set, those packages and `crunch` are selected too.
- Package search: the `Makefile`s (other than `build-*`) in `userland/firmware/*/`, `userland/base/*/` and `*/*/`,
  `userland/desktop/*/` and `*/*/`, `userland/x11/*/` and `userland/tests/*/`. The name of the
  directory is the name used to select a package, and selecting `NAME` also selects the `NAME-firmware` and `NAME-test`
  directories (`pkg_aliases`).
- Rules: for each package it creates `$(BUILD)/packages/<name>/.stamp` and runs a child make with `make -C <directory>`.
  Each package is given the platform's `USER_CFLAGS` and so on. `programs` collects the stamps of the selected packages.
- Dependencies between packages (for example a library that must be built first) are listed lower down in the file, as
  rules between stamps.
- `firmware-licenses` runs, one after another, the license confirmation of each selected firmware package
  (`yes | make firmware-licenses`).
- When the configuration stamp (`$(BUILD)/.package-config`: the configuration file, the command line's variables and the
  flags the platform gives the packages) or `userland.mk` itself changes, the make of every package is
  run again. The make of one package is run again when a file of its directory changes, is added or is taken away (the
  list of the files is kept in `$(BUILD)/packages/<name>/sources`), and when a file its last make read changes or is taken
  away, anywhere in the tree outside the build directory: the package's make writes the sources, data, headers and
  makefiles it read to `$(BUILD)/packages/<name>/inputs`. A Makefile whose own rule reads a file outside its directory
  adds it to `STANDALONE_INPUTS`. A file added to another directory is not noticed by itself: a Makefile that looks for
  files there by name adds the directory to `STANDALONE_INPUTS` as well.
- Records: a package's make writes `$(BUILD)/packages/<name>/root-files`, the list of the files it puts in the root with
  their modes, and `userland.mk` writes `needs` beside it, the names of the packages made before it. The root tree is
  assembled from these records.

How to write the package side is described in `userland/base/package.mk` (`PROG`, `SRCS` and so on).

**`rootfs.mk`** defines how the root tree (`$(BUILD)/rootfs/`) is assembled.

- A list of directories, and lists of account, configuration and service files with their modes (`ROOTFS_*`).
- The macro `ROOTFS_TREE_RULE` that generates the rule (arguments: the architecture id, the list of inputs, and the list
  of `--file`/`--mode` items). The tree is built in this order. (1) Empty directories, `lib/arch.id` and
  `etc/zedbsd-root`. (2) The files that the records of the selected packages, and of the packages they need, list
  (`mk/tools/rootfs-packages.py`). Nothing else under `$(BUILD)` is copied, so files left there by an earlier build do
  not reach the root. (3) The `--file`, `--subtree` and `--mode` lists (in the order: the configuration
  stamp, the platform's list, the packages' lists and records, then `ROOTFS_EXTRA_FILES`; `--file` and `--subtree` are
  processed first and `--mode` after them). (4) Symbolic links (`ROOTFS_PACKAGE_LINKS` and the packages' records).
  (5) Development headers and libraries (copied from the sysroot when `CONFIG_ROOTFS_DEVELOPMENT` is `y`, removed when it
  is `n`).
- A stamp (`$(BUILD)/.rootfs-config`) so that the tree is rebuilt only when the configuration changes.

**`tracking.mk`** adds tracking for rebuilds. It is read at the end of the platform `Makefile` (because it refers to the
object lists and flags that the platform's files define).

- The sysroot follows the list of the public headers: a header taken away from `include/` is taken away from the sysroot
  (`mk/tools/sysroot-headers.c`, built with `$(HOST_CC)` as `$(BUILD)/sysroot-headers-host`, which removes nothing
  outside the build's own `sysroot/usr/include`).
- Kernel objects follow a flag stamp (`$(BUILD)/.kernel-flags`) and the header dependencies the compiler writes
  (`-MMD -MP`). On the platforms that read `mk/toolchain-zcc/vmunix.mk`, they also follow the record of the kernel's
  compiler (`$(BUILD)/.kernel-toolchain`, written by that file), so changing `KERNEL_TOOLCHAIN` makes them all again.
- Libc objects work the same way (`$(BUILD)/.libc-flags`).
- Package stamps depend on the completion of the sysroot (`SYSROOT_COMPLETE_STAMP`): a new C library, start file or
  compiler runtime runs the make of every package, which links its programs and shared libraries again.

A boot loader's objects are tracked by the platform's own `bootloader.mk`, in the same way. On `x86_64` the UEFI loader
follows `$(BUILD)/uefi/.toolchain`, the record of its tools and compile command (`UEFI_TOOLCHAIN`, `VERSION`, flags).

## 4. `mk/platform-*/`

### 4.1 The platform `Makefile` and the stage files

A platform `Makefile` is called from the top level with `make -f mk/platform-<platform>/Makefile`. The structure is
nearly the same across the 11 platforms, with `platform-x86_64/Makefile` as the reference.

```make
include mk/config.mk                         # defaults of the selectable items (?=)
include mk/platform-x86_64/defaults.mk       # platform defaults (:=)
include $(ZEDBSD_CONFIGMK)                   # the user's configuration

include mk/toolchain-llvm/llvm.mk            # compiler definitions
toolchain-platform: toolchain-llvm           # toolchain-zcc when USERLAND_TOOLCHAIN is zcc
toolchain-cached-platform: toolchain-llvm-cached

include mk/toolchain-zcc/zcc.mk              # zedBSD's own cc and tools (x86_64, vf2, mp1, rpi4 and rpi5)
toolchain-platform-zcc: toolchain-zcc

include mk/platform-x86_64/libc.mk           # stage files
include mk/platform-x86_64/sysroot.mk
include mk/toolchain-zcc/sysroot.mk          # libc and the sysroot with zcc (x86_64, vf2, mp1, rpi4 and rpi5)
include mk/platform-x86_64/vmunix.mk
include mk/toolchain-zcc/vmunix.mk           # the kernel with zcc (x86_64, vf2, mp1, rpi4 and rpi5)
include mk/platform-x86_64/firmware.mk
include mk/platform-x86_64/bootloader.mk
include mk/platform-x86_64/programs.mk
include mk/platform-x86_64/rootfs.mk
include mk/platform-x86_64/image.mk

include mk/tracking.mk                       # last
```

The order of precedence for configuration (later wins) is: `mk/config.mk` (`?=`), the platform's `defaults.mk` (`:=`;
`ARCHITECTURE` and `BOARD` use `override`), `ZEDBSD_CONFIGMK` (the user's file), then the command line. So `defaults.mk` is
where the per-platform default of each option in `mk/config.mk` is decided.

The role of each stage file (using `platform-x86_64` as the example; the names correspond to the `<stage>-platform`
targets):

| File | Role | Main targets and products |
|---|---|---|
| `defaults.mk` | `ARCHITECTURE` and `BOARD`, the defaults of `CONFIG_*`, and the list of packages to include with `CONFIG_USERLAND_PROGRAMS +=` | (variables only) |
| `libc.mk` | Reads `mk/libc.mk` and sets the platform's flags (`<ARCH>_LIBC_STATIC_CFLAGS`, `..._DYNAMIC_CFLAGS`) and rules | `libc-platform`. In `$(BUILD)/libc/`: `libc.a`, `libc.so`, `libm.a`, `libpthread.a`, `libdl.a`, `librt.a` and `libxnet.a` (empty archives: the C library carries their functions), `libutil.a`/`.so`, `ld.so` (`src/rtld`), `libc.o`, `crt0.o`, `crt1.o`, `libzedbsd-compiler-rt.a`/`.o`, `libzedbsd-builtins.a` and `libclang_rt.builtins.a` |
| `sysroot.mk` | Copies the public headers (`include/libc`, `include/uapi`) to `$(BUILD)/sysroot/usr/include`, and the libraries, crt files and linker scripts (`user.ld`, `vmunix.ld`) under `usr/lib`; shared libraries are also placed in `$(BUILD)/dynamic/`. Finally it links a small program as a check | `sysroot-platform`, stamp `$(BUILD)/sysroot/.zedbsd-sysroot-complete` |
| `vmunix.mk` | Reads `mk/kernel.mk` and sets `KERN_CPPFLAGS` and `KERN_CFLAGS`, the HAL and platform kernel sources (`KERN_SOURCES`, `KERN_ASM`), the object list `VMUNIX_OBJS` and the link rule | `vmunix-platform`, `$(BUILD)/vmunix`. After linking, it checks that there are no unresolved symbols |
| `firmware.mk` | Fetches firmware and device trees (an empty target on platforms that have none) | `firmware-platform`, `firmware-licenses-platform` |
| `bootloader.mk` | Builds the files used for booting (an empty target on platforms that have none) | `bootloader-platform` |
| `programs.mk` | Reads `mk/userland.mk` and sets `USER_CPPFLAGS` and `USER_CFLAGS`, which are passed to the package makes | `programs` (defined by `userland.mk`) |
| `rootfs.mk` | Reads `mk/rootfs.mk` and calls `ROOTFS_TREE_RULE` with the platform's id | `rootfs-platform` (`$(BUILD)/rootfs/.stamp`) |
| `image.mk` | Gathers the parts and builds the disk image (Section 4.3). `image-platform` depends on `rootfs-platform` (except on `mac68k`, which has no root tree yet) | `image-platform`, `$(BUILD)/hdd-image.img` |
| `Makefile` | Decides the order in which the files above are read | `toolchain-platform`, `toolchain-cached-platform` (and `toolchain-platform-zcc`, x86_64, vf2, mp1, rpi4 and rpi5) |
| `vmunix.ld`, `user.ld` | Linker scripts for the kernel and for user programs (`user.ld` goes into the sysroot) | |
| `zedbsd.cfg` | The source of the boot-time configuration (`kernel=`, `rootpart=`, `swap0=` and so on). The `image.mk` of x86 and PC-98 adds lines according to config options before putting it in the image | |

`firmware-licenses-platform` calls `firmware-licenses` of `mk/userland.mk` even on platforms that need no firmware, and
confirms the licenses of the selected firmware packages.

### 4.2 Differences between platforms

| Platform | `ARCHITECTURE` / `BOARD` | Boot | Image |
|---|---|---|---|
| `x86_64` | x86_64 / pcat | UEFI (`BOOTX64.EFI`), BIOS (stage1, `stage2-chain`, `partition-pbr`, `BOOTZBSD.EXE`), or both (hybrid). Selected with `VARIANT` (default `uefi`) | `make-x86-hdd-image.py`. FAT boot partition, UFS root, swap |
| `i386` | i386 / pcat | `bootloader-platform` builds the BIOS stages (there is also a rule for `BOOTX32.EFI`). The image is BIOS (`image.mk` passes `--variant bios`) | `make-x86-hdd-image.py` |
| `pc9821`, `pc9801ns` | i386 / pc98 | The PC-98 loader stages: stage1 (IPL), stage2 (LBA2 loader), `partition-pbr` and `BOOTZBSD.EXE`. After linking, `patch-stage2.py` fixes the kernel's header | `make-pc98-hdd-image.py` (number of heads: 8 for `pc9821`, 4 for `pc9801ns`) |
| `rpi4` | arm64 / rpi4 | The Raspberry Pi firmware (`start4.elf` and others) reads the kernel (the flat binary `vmunix`) from the FAT partition of the SD card. `config.txt`, `cmdline.txt` and the device tree are generated | `make-rpi4-ufs-root-hdd-image.py` (`make-rpi4-hdd-image.py` builds an MBR/FAT32 boot partition, and the UFS root and swap are added) |
| `rpi5` | arm64 / rpi5 | The EEPROM bootloader reads `config.txt`, the kernel and the device tree from FAT | Same tool as `rpi4` |
| `vf2` | riscv64 / vf2 | The vendor U-Boot loads `BOOTRISCV64.EFI` from the EFI system partition. `boot.scr`, `uEnv.txt` and the device tree are also placed | `platform-vf2/tools/make-vf2-hdd-image.py` |
| `mp1` | riscv64 / mp1 | The SoC's boot ROM starts the boot loader of moonphaser-soc (`fw/mp1-bootloader/`) from the first blocks of the SD card; the loader takes the SBI firmware (moonphaser-soc's `fw/mp1-sbi/`), the device tree, the kernel and the initial ramdisk from the card's FAT32 partition (section 4.4) | moonphaser-soc's `mp1-card.py` (GPT; FAT32 boot partition, UFS root, swap) |
| `macppc32` | ppc32 / mac99 | Open Firmware boots the kernel (`\vmunix`) from the CHRP script (`\ppc\bootinfo.txt`) on the HFS boot partition. No loader is built | `make-macppc32-image.py` (Apple partition map, HFS, UFS, swap) |
| `macppc64` | ppc64 / macppc64 | Same form as `macppc32`. A 32-bit ELF container (`vmunix.elf32`) is handed to Open Firmware | `make-macppc32-image.py` |
| `mac68k` | m68k / mac68k | The ROM reads the boot block through the disk driver, and the second stage `zedboot` reads the kernel (`bootloader/mac68k/`) | `make-mac68k-image.py` (Apple partition map, HFS, UFS, swap). It contains no disk driver; the one installed by Apple's tools is used |

How complete the set of stage files is on each platform:

- `mac68k`: has no `user.ld`. Its `libc.mk`, `sysroot.mk`, `programs.mk` and `rootfs.mk` hold only an empty target (the
  kernel uses the headers in `include/libc` rather than a libc, and `image.mk` makes the minimal root itself), and its
  `firmware.mk` is read. `vmunix.mk` reads `mk/kernel.mk`, so the kernel links the common sources with the HAL, and
  `make PLATFORM=mac68k disk` works. `defaults.mk` sets `PLATFORM_TOOLCHAIN := gcc`, and the `Makefile` reads
  `mk/toolchain-gcc/gcc.mk` (`toolchain-platform` is `toolchain-gcc`, and `toolchain-cached-platform` is
  `toolchain-gcc-cached`).
- `mp1`: has no `zedbsd.cfg` source; `image.mk` writes it from `MP1_BOOTARGS`. `firmware.mk` takes the source of
  the SBI firmware, the boot loader, the device tree and the card tools from moonphaser-soc into a cache, checking each
  file's SHA-256 (section 4.4), and compiles the device tree into `$(BUILD)/mp1.dtb`, which needs `dtc` on the host;
  `bootloader.mk` builds the firmware and the two loader stages, and `MP1_FIRMWARE=FILE` puts another firmware file
  on the card instead. `ramdisk-root.list` names what the initial ramdisk's root takes from the full root, and
  `RAMDISK_ROOT_MIB` is its size (`0` leaves the ramdisk out and names the card's root in `MP1_BOOTARGS`). The card
  image also needs mtools. `tools/` holds the ramdisk's tool. Section 4.4 describes the card.
- `macppc64`: has no `zedbsd.cfg`. Its `Makefile` defines no `toolchain-cached-platform`.
- `macppc32`: has a `zedbsd.cfg`, but `image.mk` does not use it.
- `rpi4`, `rpi5` and `vf2`: `firmware.mk` fetches the firmware and device tree. The fetch into the cache checks the size
  and SHA-256, and the license confirmation is done (through the mechanism of `userland/firmware/zedbsd-firmware.mk`).
- Extra files that some platforms have: `config.txt` and `*-boot-firmware.notice` for `rpi4` and `rpi5`,
  `rpi4/tools/make-rpi4-config.py`, `boot.cmd`, `uEnv.txt`, `dtb.LICENSE`, `config.txt` and `tools/` for `vf2`,
  `x86_64/bootcfg/` (three examples of `zedbsd.cfg`), `moonphaser-soc.sha256` for `mp1`, and `pc9801ns/README.md` (notes
  about the platform).

### 4.3 The common shape of `image.mk`

The `image.mk` files of x86_64, i386, pc98, rpi4, rpi5, vf2 and mp1 have parts of the same shape (the details differ by
platform).

1. The host image tool: `mk/tools/zedimage-host.c`, built with `$(HOST_CC)` (`$(BUILD)/zedimage-host`). It does the
   actual work of writing the root UFS image.
2. The root UFS image: `mk/tools/make-rootfs.py` builds it from `$(BUILD)/rootfs/` (`--profile` is the platform's
   architecture).
3. The swap image: `mk/tools/make-swapfile.py`.
4. The boot configuration file: on x86 and PC-98, lines depending on `CONFIG_GRAPHICAL_LOGIN` and
   `CONFIG_QUIET_BOOT` (`login=graphical`, `kmsg=quiet`) are added to the `zedbsd.cfg` source. (With
   `CONFIG_BOOT_SPLASH`, the x86_64 images that start by UEFI also get `logo=firmware`, `kmsg=quiet` and
   `menu.wait=0`, so the firmware's logo stays on the screen under the turning dots; the other platforms ignore it.) On rpi4 and
   rpi5, `bootloader.mk` generates `cmdline.txt` and `config.txt`, and on vf2 and mp1 `image.mk` generates `zedbsd.cfg`. A file is
   replaced only when its contents change.
5. The disk image itself, `$(BUILD)/hdd-image.img`: the platform's image tool is given the kernel, the bootloader and
   the images above. The sizes can be changed with variables such as `ROOT_MIB` and `SWAP_MIB`.
6. `check-disk-image`: checks the image with `mk/tools/check-*-image.py` (present on many platforms; on vf2 the tool is
   in the platform's `tools/`, and mp1 uses moonphaser-soc's `mp1-card.py check`).

### 4.4 The SD card of mp1

The boot loader and the SBI firmware are part of [moonphaser-soc](https://github.com/awemorris/moonphaser-soc)
(`fw/mp1-bootloader/`, `fw/mp1-sbi/`, `fw/mp1-common/`), not of this tree. `firmware.mk` takes the files that
`moonphaser-soc.sha256` lists from one commit of it (`MP1_SOC_REVISION`), checks each file's SHA-256 and keeps them
in `MP1_SOC_CACHE_ROOT/COMMIT/` (by default under `build/sources/firmware/moonphaser-soc/`), which is
`MP1_SOC_DIR` below. So a clone of zedBSD alone cannot build the card: the first build needs a network, or
`MP1_SOC_TREE`; after that it works offline. `make PLATFORM=mp1 firmware` fetches them.

Every build that uses the files checks the cache again by their contents, not their times: a cache that holds the
listed contents is left as it is, wherever they came from, and nothing is built again. A file that is missing or
differs is taken again, from GitHub or from `MP1_SOC_TREE`, before anything is compiled from it. The cache's path
has no spaces.

- `MP1_SOC_TREE=DIR` takes the files from DIR, a checkout or a copy of moonphaser-soc, instead of GitHub. They are
  checked the same way; a git work tree that holds the commit gives the commit's files, whatever it has checked out.
- `MP1_SOC_UNVERIFIED=y`, with `MP1_SOC_TREE`, builds from that tree as it is, with no check and no cache,
  for work on the loader; DIR then is a path without spaces.

The card has a GPT: the boot ROM's header is in block 0, its copy in block 64, and the two stages of the loader are
in blocks 65 to 2015, behind the GPT's entries (moonphaser-soc's `fw/mp1-bootloader/README.md`). Partition 1
(`mp1-boot`) is a FAT32 volume of `MP1_BOOT_MIB` MiB (256 by default, at least 129), partition 2 (`zedBSD-root-sd`)
the UFS root (`ROOT_MIB`) and partition 3 (`zedBSD-swap`) the swap (`SWAP_MIB`; `0` leaves it out). The first usable
block is 2048.

Another computer can replace the files of the FAT32 partition: `sbi.bin`, `mp1.dtb`, `vmunix`, `zedbsd.cfg` and
`ramdisk.img`. The loader takes `sbi.bin` up to 1 MiB, and checks only the file's size: a replacement firmware must
also keep its code, data, stack and heap within that 1 MiB while it runs, as the device tree follows it in memory.

A partition tool that writes block 0 anew (`fdisk` `g` or `o`, `sgdisk -Z`) erases the boot ROM's header, after
which the card no longer starts; write the loader again with

    $(MP1_SOC_DIR)/fw/mp1-bootloader/tools/mp1-stage.py install --stage1 $(BUILD)/mp1-loader/stage1.bin \
        --stage2 $(BUILD)/mp1-loader/stage2.bin CARD_IMAGE

(it writes regular files only; copy the image back to the card).

Whether the image reaches a login on the machine has not been checked. The loader adds `boot0=UUID=` with the serial
of the FAT32 volume to the command line, and the kernel stops before it mounts the root when it cannot open that
volume; the kernel reads the card with the driver of the SoC's SD host (`CONFIG_DRIVER_MP1_SDIO`, mp1-mmc(4)).

## 5. The toolchain and `mk/tools/`

### 5.1 `mk/toolchain-llvm/`

This defines how the project's LLVM (clang, lld, llvm-ar and so on) is fetched and built.

| File | Contents |
|---|---|
| `llvm.mk` | Decides the target triple from `ARCHITECTURE`, and `CC`, `LD`, `AR` and so on, and `CFLAGS` (`--target`, `--sysroot`). Targets: `toolchain-llvm` (build from source and install into `build/llvm/`), `toolchain-llvm-cached` (fetch a prebuilt archive, check its SHA-256 and extract it), `llvm-download` and `llvm-source` |
| `version.mk` | The version, the URL and SHA-256 of the source archive, the patch level, and the name and SHA-256 of the cache archive |
| `patches/` | Patches applied to the LLVM source (in name order) |
| `Makefile` | A stand-alone entry point, `make -C mk/toolchain-llvm` (the caller supplies `KERNEL_LTO`) |

The extracted source is judged by the archive and patch hashes recorded in `.patched`, and is used as it is when they
match. The install location (`build/llvm/`), the source (`build/llvm-source/`) and the work directory
(`build/llvm-build/`) are directly under the repository's `build/`, not under `BUILD`, and are shared between platforms.
A `BUILD` that is one of these directories or lies in one, also through a symbolic link, stops the make with an error.
`KERNEL_LTO_CFLAGS` is derived from the value of `KERNEL_LTO`, but the current platform `vmunix.mk` files do not use it.

### 5.2 `mk/toolchain-gcc/`

This builds a GNU toolchain from GNU release tarballs, for architectures that LLVM does not cover. The target is
`m68k-elf` (freestanding, C only, no libc is built), and it is installed into `build/gcc/`.

| File | Contents |
|---|---|
| `gcc.mk` | Compiler definitions for platforms with `PLATFORM_TOOLCHAIN := gcc`, `toolchain-gcc` (build binutils and GCC), `toolchain-gcc-cached` (fetch a prebuilt archive), `toolchain-gcc-cache-archive` (create that archive) and `gcc-download` |
| `version.mk` | The URLs and SHA-256 of the binutils, GCC, GMP, MPFR and MPC archives, and the name and SHA-256 of the cache archive |
| `patches/` | Patches applied to GCC (they align the C types of the freestanding target with zedBSD's other 32-bit ports) |
| `Makefile` | A stand-alone entry point (`make -C mk/toolchain-gcc`, which builds `toolchain-gcc`) |

The make files that read `gcc.mk` are `mk/toolchain.mk` (which `platform-macppc32` and `platform-macppc64` read) and
`mk/platform-mac68k/Makefile`.

### 5.3 `mk/toolchain-zcc/`

This builds zedBSD's own C compiler and binary tools as host programs (cross tools), with the host compiler, and
installs them into `build/zcc/bin/`: `cc`, `cpp`, `as` and `ld` (from `userland/base/cc`, by its
`tests/build-host-tools.sh`) and `ar`, `ranlib`, `nm`, `readelf`, `strip`, `objcopy` and `objdump` (from `userland/base/{ar,ranlib,nm,readelf,strip,objcopy,objdump}`).

| File | Contents |
|---|---|
| `zcc.mk` | `toolchain-zcc` (build the tools above) and the switch of the userland's commands: with `USERLAND_TOOLCHAIN=zcc`, `USERLAND_CC`, `USERLAND_AS`, `USERLAND_LD`, `USERLAND_AR`, `USERLAND_RANLIB`, `USERLAND_NM`, `USERLAND_READELF`, `USERLAND_STRIP`, `USERLAND_OBJCOPY` and `USERLAND_OBJDUMP` name these tools |
| `sysroot.mk` | With `USERLAND_TOOLCHAIN=zcc`, gives the libc and sysroot targets of the platform the commands of zcc (target-specific `CC`, `LD`, `AR`, `NM` and `READELF`) and links the program that checks the sysroot without a linker script, which the linker of zcc does not read. Those targets also depend, order-only, on zcc's own stamp, so zcc is brought up to date before they are made. It is read after the platform's `libc.mk` and `sysroot.mk` |
| `vmunix.mk` | With `KERNEL_TOOLCHAIN=zcc`, gives the kernel targets of the platform zcc's compiler (target-specific `CC`, with `--sysroot` naming the build's sysroot), `NM` and `OBJCOPY`. The linker stays `ld.lld`. It also keeps the record of the kernel's compiler (`$(BUILD)/.kernel-toolchain`), which every kernel object depends on. It is read after the platform's `vmunix.mk` |
| `Makefile` | A stand-alone entry point (`make -C mk/toolchain-zcc`, which builds `toolchain-zcc`) |

`USERLAND_TOOLCHAIN` (`llvm` by default, set in `mk/config.mk`) chooses the commands that build libc, the sysroot and the
userland programs. With `zcc`
the top-level `Makefile` builds into `build/<platform>-zcc`, and `toolchain`, on which libc, the sysroot and the userland
depend, builds zcc and does not ask for LLVM. The stages that need it, `vmunix` and `bootloader` (and so `disk`), depend
on `toolchain-llvm`, which builds LLVM when `build/llvm` does not hold it (`make toolchain-cached` fetches it instead).

`KERNEL_TOOLCHAIN` (`llvm` by default, set in the top-level `Makefile`) chooses the compiler of the kernel, apart from
`USERLAND_TOOLCHAIN` and in the same build directory: changing it compiles every kernel object again. The kernel is
linked by `ld.lld` in either case: zcc's linker reads linker scripts too, but the make files do not link the kernel with
it yet. So `vmunix` needs LLVM also when both variables are `zcc`. A newer zcc alone does not compile the kernel again. So far zcc's kernel has been brought up on
x86_64 only.

Only
`platform-x86_64`, `platform-vf2`, `platform-mp1`, `platform-rpi4` and `platform-rpi5` define `toolchain-platform-zcc` for now; on the other platforms
`make toolchain-zcc` stops with "No rule to make target". The make files that read `zcc.mk` are
`mk/platform-x86_64/Makefile`, `mk/platform-vf2/Makefile`, `mk/platform-mp1/Makefile`, `mk/platform-rpi4/Makefile`,
`mk/platform-rpi5/Makefile` and `mk/toolchain.mk`. A platform make file that
defines `toolchain-platform-zcc` must also read `zcc.mk` itself before `programs.mk`: without it
`USERLAND_CC` and the other commands stay LLVM's and the userland is built with clang without a word.

`cc`, `cpp`, `as` and `ld` are built by `build-host-tools.sh`, which chooses its own host compiler (`gcc`, else `cc`); `HOST_CC` is used for `ar`, `nm` and `strip` only. The packages' stamps do not depend on the zcc binaries, and neither do the libc objects, so after rebuilding zcc, or in a build directory whose libc LLVM made, build with a new `BUILD=` to make them again.

### 5.4 `mk/tools/`

Host-side scripts and C tools called from make. They are grouped below by purpose, with the main calling platforms in
parentheses.

**Building disk images**

| Tool | Contents |
|---|---|
| `make-x86-hdd-image.py` | x86 disks (BIOS, UEFI, hybrid) (x86_64, i386) |
| `make-pc98-hdd-image.py` | PC-98 disks (pc9821, pc9801ns) |
| `make-rpi4-hdd-image.py`, `make-rpi4-ufs-root-hdd-image.py` | The MBR/FAT32 SD image for Raspberry Pi 4 and 5, and adding the UFS root and swap to it |
| `make-mac68k-image.py`, `make-macppc32-image.py` | Apple partition map disks (mac68k, macppc32, macppc64) |
| `rootfs-packages.py` | Copies the files that the records of the packages list into the root tree |
| `rootfs-licenses.py` | Checks that each directory of licenses of the root tree has an index that names its files (licenses(5)) |
| `sysroot-headers.c` | A C program that takes the headers the tree no longer has out of the sysroot |
| `make-rootfs.py`, `zedimage-host.c`, `zedimage.py`, `ufs_format.py` | Build a UFS image from the root tree. `zedimage-host.c` is the C program that writes the image, `zedimage.py` is a helper that calls it, and `ufs_format.py` is a Python UFS writer |
| `make-swapfile.py`, `make-data-image.py`, `overlay_journal_format.py` | The swap file, the data image that an overlay writes to, and the initial form of its journal |
| `hfs.py`, `apm.py`, `apm-driver-dump.py` | An HFS volume, the Apple partition map, and a development helper that extracts the driver from an Apple disk |

**Finishing boot components**

| Tool | Contents |
|---|---|
| `finalize-bios-stage2.py` | Finishes the size and checksum header of a BIOS second stage (`--machine` selects PC/AT or PC-98) |
| `finalize-mac68k-stage2.py` | Finishes the mac68k second stage and its relocations |
| `patch-stage2.py` | Validates the PC-98 kernel ELF and rewrites its header |
| `make-mz-exe.py` | Wraps a real-mode image as a DOS MZ executable (`BOOTZBSD.EXE`) |

**Checks**

| Tool | Contents |
|---|---|
| `check-x86-hdd-image.py`, `check-pc98-hdd-image.py`, `check-rpi4-hdd-image.py`, `check-mac68k-image.py` | Checks of each disk image (the `check-disk-image` of each `image.mk`) |
| `check-ufs-image.py` | Checks a UFS image |
| `check-arm64-vmunix.py` | Checks the arm64 kernel ELF and image (rpi4, rpi5) |
| `check-dynamic-elf.py` | Rejects dynamic ELF features that `ld.so` cannot handle (used by external packages) |

A rule that links or builds an output and then runs a check on it writes to `$@.tmp`, runs the checks on `$@.tmp`, and only then runs `mv -f $@.tmp $@`. A failed check therefore leaves no `$@` that the next make would take as up to date.

**Cross environment and package helpers**

| Tool | Contents |
|---|---|
| `gen-cross-toolchain.sh`, `gen-meson-cross.sh` | Called by `cross-env.mk`. They generate the compiler wrappers and the CMake and Meson files |
| `keiland-prerequisites.sh` | Called by `apps/keiland/linux/Makefile` and `apps/keiland/freebsd/Makefile`. It checks the host's packages |
| `gen-removed-files.py` | From the packages' records, builds the "list of moved files" that `sysinst prune-moved` uses |
| `installer-manifest.py`, `installer-units.py`, `installer-live.py`, `installer-root-size.py` | Split the installer's image into units and assemble it |
| `tr.py` | Keiland's translation catalogs |

**Others**

| Tool | Contents |
|---|---|
| `zedbuild.py` | Helpers shared by the scripts above |
| `release/` | Tools for releases: the nightly package (`zedbsd-nightly.mk` is used on its own and the top-level `Makefile` does not read it), the license inventory (`license-inventory.py` reads the `+LICENSE` indexes and `license-components.json` for required directories, covered source paths, version variables and GPL decisions), uploading to R2 and choosing the old nightly and UAT releases that CI deletes from R2 and GitHub (`r2.py`; a release is published with the time of its commit, so that builds that end out of order keep the order of their commits), the split of the installer's system payload into the kernel's and the root file system's tarballs (`split-system-payload.py`) and tag checks (`release-tag.py`) |

`tools/` directories inside platform directories: `platform-rpi4/tools/make-rpi4-config.py` (generates `config.txt` to
match the options), `platform-vf2/tools/` (`make-vf2-hdd-image.py`, `check-vf2-hdd-image.py`,
`make-bootriscv64.py`, `check-bootriscv64.py` and `make-uboot-script.py`), and `platform-mp1/tools/make-mp1-image.py`
(the small root's tree and the ramdisk's image; moonphaser-soc's `mp1-card.py` writes and checks the card).

## 6. Adding options and files

The rules are as follows.

- **The top-level `Makefile` contains only the ordering of targets and the order of includes.** Put the contents in
  `mk/`: `mk/<subject>.mk` for what is shared, and `mk/platform-<platform>/<stage>.mk` for what is specific to a platform.
- **Keep names consistent.** A `CONFIG_*` name must be the same in four places: `mk/config.mk`, `defaults.mk`,
  `mk/kernel.mk` and the `#if` in the source.
- **Respect the reading order.** A rule that uses a variable must be read after the mk file that defines it. The platform
  `vmunix.mk` rebuilds `KERN_CPPFLAGS` and `KERN_CFLAGS` with `:=`, so a flag added from the common side must be added
  with `+=` after that.
- Give each `ifeq`, `ifneq`, `ifdef` and `ifndef` block a comment saying what it decides, and separate blocks with a blank
  line.
- A child make runs in a different directory, so write paths from the repository root (`$(REPO_ROOT)/...`).
- A file whose contents depend on a configuration value is generated every time and replaced with `mv` after a `cmp -s`
  only when it has changed.

### 6.1 A new option

1. In `mk/config.mk`, put `CONFIG_NAME ?= n` in the right section, with the `# [name]` and `#  - Description:` comments
   (and `#  - Depends:` if there is one).
2. For a kernel option, add a `# [name]` section to `mk/kernel.mk`.

   ```make
   # [Example driver]
   ifneq ($(filter y,$(CONFIG_DRIVER_EXAMPLE)),)
   KERN_CPPFLAGS += -DCONFIG_DRIVER_EXAMPLE=1
   KERN_SOURCES += \
   	src/drivers/example/example.c
   KERN_MANPAGES += example
   endif
   ```

3. If a platform enables it by default, add `CONFIG_DRIVER_EXAMPLE := y` to that platform's `defaults.mk`.
4. Use the same name in the `#if` on the source side.
5. Put an option used only for tests in `mk/test-config.mk` and `mk/test-kernel.mk`.

### 6.2 A new source or package

- A kernel source: if it belongs to an option, add it to `KERN_SOURCES` in that option's section of `kernel.mk`. If it is
  a HAL or driver that belongs to one platform, add it to that platform's `vmunix.mk`. If it is always needed, add it to
  the list at the top of `kernel.mk`.
- A libc source: `LIBC_SOURCES` (or `LIBM_SOURCES`) in `mk/libc.mk`. It goes into the libc of every platform that reads it.
- A userland package: put a `Makefile` that reads `package.mk` in `userland/<group>/<name>/`, and add the name to
  `CONFIG_USERLAND_PROGRAMS` in the platform's `defaults.mk` (or in the user's configuration). One package may build
  several programs and libraries. If a library from another package is needed first, add a rule between stamps to
  `mk/userland.mk`. **A file of the root that the Makefile makes with a rule of its own (not with a declaration of
  `package.mk`) must be added to `STANDALONE_ROOT_FILES`**, as `PATH:MODE:SOURCE` with the source relative to `$(BUILD)`.
  Nothing notices a missing one: the build succeeds, and the root does not have the file.
- A new group of objects that needs rebuild tracking should also be added to `mk/tracking.mk`.

### 6.3 A new platform

Using a similar platform's directory as the starting point, create the stage files of Section 4.1 and a `Makefile` in
`mk/platform-<name>/`. If you keep the include order of the `Makefile` (`config.mk`, `defaults.mk`, `ZEDBSD_CONFIGMK`,
the toolchain, the stages, then `tracking.mk`) and the `<stage>-platform` target names, the platform can be used with
`make PLATFORM=<name> ...` without changing the top-level `Makefile`. The list printed when `PLATFORM` is empty is in the
top-level `Makefile`, so add the platform there if needed.

### 6.4 Checking after a change

- Use `make -n` to see whether the commands that would run are what you intended. Note, however, that the clang rule in
  `toolchain-llvm/llvm.mk` contains `$(MAKE)` in a single line, so it runs even under `-n` (`make llvm-source` and
  `mkdir` and the cmake configuration are executed, and `build/llvm-build/` is created). Be careful when doing a dry run
  of a target that includes `toolchain`.
- Use `make -p` to see whether variables expand as intended.
- Run a second time without changing anything, and check that nothing is rebuilt.
- Change one header (or flag), and check that only the objects that depend on it are rebuilt.

If a change alters the framework (the ordering of targets, the order of includes, the variable mechanism, or how defaults
are decided), or alters the default or meaning of something that already exists, present a proposed diff and have it
reviewed before applying it. If you are only adding files or options, add them directly following the rules above.
