# C interfaces and compatibility profile

Status: specification

zedBSD supplies its own target libc and its own system call and device ABI. A
familiar function name or a feature-test macro is not evidence of complete
POSIX or SUS conformance, Linux binary compatibility or BSD disk
compatibility. Conformance work is ongoing.

## Feature selection

[features.h](../../include/libc/features.h) is the source of truth. It declares:

| Declaration | Value or selection |
| --- | --- |
| `_POSIX_VERSION` | `202405L` |
| `_POSIX2_VERSION` | `200809L` |
| `_XOPEN_VERSION` | `700` |
| `__KERN_POSIX_2024_VISIBLE` | 1 when `_POSIX_C_SOURCE >= 202405L` or `_XOPEN_SOURCE >= 800`, otherwise 0 |
| `__KERN_LEGACY_VISIBLE` | 1 when neither selector is defined, or the one defined is below those thresholds; otherwise 0 |
| `_POSIX_THREADS`, `_POSIX_TIMERS`, `_POSIX_MONOTONIC_CLOCK` | `200809L` |
| `_POSIX_DEVICE_CONTROL`, `_POSIX_ASYNCHRONOUS_IO` | `202405L` |
| `_POSIX_THREAD_SAFE_FUNCTIONS`, `_POSIX_THREAD_PRIO_INHERIT`, `_POSIX_THREAD_PRIO_PROTECT`, `_POSIX_PRIORITIZED_IO`, `_POSIX_TYPED_MEMORY_OBJECTS` | `-1` (not supported) |

`_POSIX_ASYNCHRONOUS_IO` is advertised although every `aio_*` and `lio_listio`
request completes inside the call that submits it, which the standard allows;
`aio_reqprio` other than 0 is refused. These are the implementation's own
declarations, not an independent certification. The selector threshold 800 and the reported X/Open version 700
must not be read as full SUS Issue 8 support. Use one consistent selector
before including any public header. Header visibility, link availability and
runtime behaviour are separate: unsupported operations report through the
call's documented return value and `errno`, so do not infer success from
`_POSIX_VERSION` alone.

## ABI boundary

[uapi/types.h](../../include/uapi/types.h) selects `uapi_ptr_t` as 64 bits when
`KERN_USER_ABI_LP64` is defined and 32 bits otherwise. The build defines the
macro for an LP64 target; when it does not, the header defines it from the
compiler's `__LP64__`. Structures that contain that type, and ioctl
encodings, must be compiled for the intended ABI. Do not copy host Linux
structures, assume every UAPI record has one size on all architectures, or
pass a host process's pointer to a guest kernel.

The exact interfaces are zedBSD specific: [evdev](evdev.md) is a bounded
compatibility profile, [console, graphics and system controls](control-devices.md)
are native, and [executable TLS](executable-tls.md) defines the thread-pointer
layouts. None of them claims Linux or BSD binary compatibility.

## OpenGL and GLX

`libGL.so` holds OpenGL only. GLX is a separate library, `libGLX.so`, shipped
with the X11 server for the compositor (x86_64 images). An X program that uses
GLX links both (`-lGL -lGLX`); a program ported from a system whose `libGL`
also provides `glX*` functions needs `-lGLX` added.

## Checking an application

Build against the [project sysroot](../howto/build-from-source.md), check the
declarations and symbols the program needs, and exercise failure paths on the
target. For example `isatty` reports termios support, and `ttyname_r` must name
the real terminal and fail for a non-terminal.

The filesystem and atomic-publication interfaces have their own restrictions
([block and storage interfaces](block-and-storage.md)): zedBSD's single UFS
formatter is not a claim that arbitrary FreeBSD or NetBSD filesystems can be
mounted or rewritten.
