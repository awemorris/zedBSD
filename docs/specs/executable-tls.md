# Executable thread-local storage

Status: specification

zedBSD executables, static and dynamic, use ELF `PT_TLS` for thread-local
storage. The compiler's local-exec accesses work against a thread pointer
(TP). The loader (`exec`) builds the first thread's TLS and control block, and
the C library builds those of later threads, both from the layout helpers in
[uapi/tls.h](../../include/uapi/tls.h), so the two always agree.

## Layouts

A thread's mapping holds one static TLS area and one thread control block
(TCB). Two placements exist, selected by `KERN_TLS_STATIC_VARIANT`:

| Variant | Used on | Placement |
| --- | --- | --- |
| II | amd64, i386 and the other processors not listed for variant I | The TLS block ends where the TCB starts. The TP register is FS (amd64) or GS (i386) and the first word at the TP is the TP's own address |
| I | m68k (X68000), PowerPC, arm64 and riscv64 | The TCB sits in a reserve of `KERN_TLS_TCB_RESERVE` (4096) bytes at the start of the mapping; the TLS area starts on the page boundary right after it |

In variant I the area after the reserve holds, in order, the processor's gap
(`KERN_TLS_STATIC_GAP`: 16 bytes on arm64, which the AArch64 ABI keeps for
its own TCB and compiled code never reads; none elsewhere), padding, and the
executable's block. The padding puts the block's start at the segment's
`p_vaddr` modulo its `p_align`, which is where the linker's local-exec offsets
expect it (lld: `gap + ((p_vaddr - gap) & (p_align - 1))`). On m68k and
PowerPC a segment must start on its alignment, so there is no padding and the
block starts right after the reserve.

On the MC68030 there is no TP register: compiled code calls `__m68k_read_tp`
([source](../../src/libc/m68k-read-tp.c)), which returns the thread's TCB
address plus 4096 plus `0x7000` as the TP, as the m68k TLS ABI places the block
`0x7000` bytes below the TP. The PowerPC TP also points `0x7000` past the
block. On arm64 (`TPIDR_EL0`) and riscv64 (`tp`) the TP is the end of the
reserve, the start of the area. On 32-bit ARM the TP is `TPIDRURO`; 32-bit
ARM and riscv32 keep the variant II placement for now, although their ABIs
are variant I.

The first word of the TCB, `struct kern_tls_prefix`, records the mapping, the
read-only initial template (address and size), the block's memory size and
alignment, and the placement distance. In variant II the distance runs from
the block's start up to the TCB; in variant I it runs from the end of the
reserve to the block's end (gap and padding included), so the block starts
`distance - memory_size` bytes after the reserve and a later thread is placed
from the prefix alone.

### The thread's TLS value

The value `thread_create`, `thread_self` (`KERN_THREAD_SELF_GET_TLS` and
`KERN_THREAD_SELF_SET_TLS`) and `exec` carry is what the hardware layer writes
into the TP register: unchanged on amd64, arm64 and riscv64, with the ABI's
bias added on PowerPC (`hal_task(9)`). It is the TCB's address everywhere
except arm64 and riscv64, where it is the ABI's TP and the TCB lies
`KERN_TLS_POINTER_OFFSET` (4096) bytes below it. The kernel never converts it; the loader and the C
library do, through `kern_tls_control_from_pointer()` and
`kern_tls_pointer_from_control()` in [uapi/tls.h](../../include/uapi/tls.h).
A value of 0 means the thread has no TCB and converts to 0 both ways. The
kernel refuses with `EINVAL` a value, given to `thread_create` or to
`KERN_THREAD_SELF_SET_TLS`, whose TCB would not lie below the end of user space
(`kern_tls_value_valid()` in [kern/tls-range.h](../../include/kern/tls-range.h)). The
`runtime_tcb` the threads library keeps for a thread is this value; the
library only passes it back to the loader and to `thread_create`.

## Loading rules

- At most one `PT_TLS` segment is accepted. The block is limited to 1 MiB
  (`KERN_TLS_MEMORY_MAX`) and its alignment to 4096 bytes
  (`KERN_TLS_ALIGN_MAX`); a non-trivial alignment must be a power of two and
  `p_offset` and `p_vaddr` must agree modulo the alignment. On m68k and
  PowerPC `p_vaddr` must also be a multiple of the alignment. A bad TLS header
  makes `exec` fail with `ENOEXEC` ([source](../../src/kern/exec/elf.c)).
- Static executables with `PT_TLS` are accepted on amd64, i386, m68k, PowerPC,
  riscv64 and arm64.
- `exec` builds the first TLS block and TCB in the new address space before
  switching to it. If building fails, the old process is kept and the call
  fails with the ordinary error (for example memory exhaustion).
- An executable with no TLS, or with an empty `PT_TLS`, still runs.

## Threads and fork

`pthread_create` copies the executable's read-only initialization template
into the new thread's block ([source](../../src/libc/static-tls.c)); values a
parent changed are not inherited, and `.tbss` starts as zero. `fork` copies the
address space, so the child starts with the caller's current TLS values and
later changes are separate. A finished thread's TLS mapping is reclaimed by
the joiner or, for a detached thread, by the reaper.

## Dynamic programs

The dynamic runtime (`rtld`) owns general-dynamic TLS, `__tls_get_addr` and
the DTV. A linker turns a dynamic executable's access to its own TLS into a
fixed offset from the TP as well (lld always relaxes TLS descriptors and
general-dynamic accesses in an executable, PIE included, on arm64; on riscv64
a PIE's own accesses are local-exec too), and an executable's access to a
library's exported TLS into an initial-exec `TLS_TPREL64` (arm64, riscv64) or
`TPOFF64` (amd64) relocation. So `rtld` builds the
same kind of static area ([source](../../src/rtld/rtld.c)):

- On amd64 and i386 (variant II) the executable's block ends at the TCB and
  the other modules loaded at startup follow below it.
- On arm64 and riscv64 (variant I) the TCB is at the start of the mapping, the TP at the
  end of its reserve, and above the TP the gap, the executable's block at the
  place the linker expects, then every other module loaded at startup, each
  at its segment's `p_vaddr` modulo its alignment. A module other than the
  executable that would end past `KERN_TLS_MEMORY_MAX` stays dynamic.
- Elsewhere every module stays dynamic.

The area's initial bytes are copied into a template after relocation, so a
pointer in `.tdata` (for example a C++ `thread_local` object's vtable) is
already relocated when a thread copies it. A library opened later with
`dlopen` keeps a separately allocated block per thread, reached through
`__tls_get_addr` and the DTV; its block starts at its segment's `p_vaddr`
modulo its alignment too. An initial-exec reference to a library opened with
`dlopen` (a `DF_STATIC_TLS` library) is refused with a fatal loader error.
On arm64 a TLS descriptor for a variable of the static area resolves to the
variable's fixed offset from the TP without a call.

The AArch64 ABI's two words at the TP are zero here. glibc and FreeBSD keep
the DTV pointer there; a debugger or sanitizer that reads it from TP+0 does
not work on zedBSD.
