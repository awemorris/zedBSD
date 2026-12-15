# Base ABI version

Status: current

A program built for zedBSD depends on the base system it was built against:
the libc symbols its headers make it refer to, structure layouts, system call
numbers and meanings, and ioctl requests. The base ABI version is one integer
that names that interface, so that a package manager can tell a package that
needs a newer base from one that does not.

## The value

- The number is `KERN_ABI_VERSION` in `include/uapi/abi.h`
  (`<uapi/abi.h>`), which the kernel and the programs share. Programs
  include it as `<sys/abi.h>`, a thin header in `include/libc/sys` that
  includes the uapi one. Both are installed in the sysroot. The uapi header
  holds nothing else and includes nothing.
- Version 1 is a base that did not publish a version. A system that has
  neither the sysctl nor the file below is taken to be at version 1.
- The version is raised by one, in the same change, whenever the base adds or
  changes an interface that a program built against the new headers can
  need: a libc symbol that a header macro or inline function refers to, the
  layout of a structure, the number or meaning of a system call, an ioctl
  request. Adding a function that no existing header macro or inline refers
  to does not raise it, because a program that calls the new function names
  it and is built against the new sysroot; when in doubt, raise it. The
  version is never lowered.

## Where it is published

| Place | Form | Used by |
| --- | --- | --- |
| `<uapi/abi.h>` (and `<sys/abi.h>`) in the sysroot | `KERN_ABI_VERSION` | ports and other builds of packages |
| sysctl `kern.abiversion` (`KERN_ABIVERSION`, `{CTL_KERN, 17}`) | `int` | `sysctl(8)`, and the note `pkg` adds to a refusal |
| `/usr/share/zedbsd/abi-version` | one line, the integer | `pkg`, for the running system and for `-r ROOT` |

The kernel returns the value it was built with. The file is made at build
time from the header (the `sysctl` package's Makefile), so the number is
written in one place.

## How ports and pkg use it

- The port framework writes `base-abi=N` into a package's `+META` from the
  `KERN_ABI_VERSION` of the sysroot's `usr/include/uapi/abi.h` the package was built
  against (the cross sysroot when cross building, the system's own header
  when built natively). It writes nothing when the header is missing.
- `pkg` installs, updates and upgrades refuse a package whose `base-abi` is
  larger than the running base, naming the package, the version it needs and
  the version the system has, unless `-f` is given. A package without the key
  is accepted. A `base-abi` that is not a positive integer makes the package
  malformed and it is refused. `pkg info` shows the value.
- The base `pkg` compares with is the one its files carry: it reads
  `/usr/share/zedbsd/abi-version` (`ROOT/usr/share/zedbsd/abi-version` with
  `-r ROOT`) and falls back to 1 when the file is absent or is not a positive
  integer. The kernel's `kern.abiversion` is not used for the decision: the
  base ABI is mostly the C library's symbols, headers and structures, which
  are the files', and the kernel is replaced on its own (`sysinst upgrade
  kernel`, a kernel built by hand). Taking the kernel's answer would let a new
  kernel over an old C library accept a package for the new base. When the
  kernel is newer than the files, `pkg` adds one line to the refusal that says
  so and names `sysinst upgrade rootfs`. A kernel older than the files is not
  an obstacle: after an upgrade of the root file system that has not been
  restarted, the files are the new base's and the packages for it are accepted.
