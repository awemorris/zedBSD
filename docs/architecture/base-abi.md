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
| sysctl `kern.abiversion` (`KERN_ABIVERSION`, `{CTL_KERN, 17}`) | `int` | `pkg` on a running system |
| `/usr/share/zedbsd/abi-version` | one line, the integer | `pkg -r ROOT` for a target that is not running; systems without the sysctl |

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
- The running base is read from `kern.abiversion`; when it does not exist,
  from `/usr/share/zedbsd/abi-version`; when that does not exist, it is 1.
  With `-r ROOT`, the base that matters is the target's, so `pkg` reads
  `ROOT/usr/share/zedbsd/abi-version` and falls back to 1.
