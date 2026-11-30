# Static executable thread-local storage

Status: specification

Statically linked zedBSD executables use ELF `PT_TLS` for thread-local
storage. The compiler's local-exec accesses work against a thread pointer
(TP). The loader (`exec`) builds the first thread's TLS and control block, and
the C library builds those of later threads, both from the layout helpers in
[uapi/tls.h](../../include/uapi/tls.h), so the two always agree.

## Layouts

A thread's mapping holds one static TLS block and one thread control block
(TCB). Two placements exist, selected by `KERN_TLS_STATIC_VARIANT`:

| Variant | Used on | Placement |
| --- | --- | --- |
| II | amd64, i386 and the other processors not listed for variant I | The TLS block ends where the TCB starts. The TP register is FS (amd64) or GS (i386) and the first word at the TP is the TP's own address |
| I | m68k (X68000) and PowerPC | The TCB sits in a reserve of `KERN_TLS_TCB_RESERVE` (4096) bytes at the start of the mapping; the TLS block starts on a page boundary right after it |

On the MC68030 there is no TP register: compiled code calls `__m68k_read_tp`
([source](../../src/libc/m68k-read-tp.c)), which returns the thread's TCB
address plus 4096 plus `0x7000` as the TP, as the m68k TLS ABI places the block
`0x7000` bytes below the TP. The PowerPC TP also points `0x7000` past the
block. On arm64, riscv64 and 32-bit ARM the TP is `TPIDR_EL0`, `tp` and
`TPIDRURO` respectively.

The first word of the TCB, `struct kern_tls_prefix`, records the mapping, the
read-only initial template (address and size), the block's memory size and
alignment, and the placement distance.

## Loading rules

- At most one `PT_TLS` segment is accepted. The block is limited to 1 MiB
  (`KERN_TLS_MEMORY_MAX`) and its alignment to 4096 bytes
  (`KERN_TLS_ALIGN_MAX`); a non-trivial alignment must be a power of two and
  `p_offset` and `p_vaddr` must agree modulo the alignment. A bad TLS header
  makes `exec` fail with `ENOEXEC` ([source](../../src/kern/elf.c)).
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

## Dynamic runtime boundary

The dynamic runtime (`rtld`) owns general-dynamic TLS, `__tls_get_addr` and the
DTV. Initial-exec or local-exec use by the start-up shared object, and static
TLS reserved for a library loaded later with `dlopen`, are not part of this
contract: static TLS support must not be read as support for those.
