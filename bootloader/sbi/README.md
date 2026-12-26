# riscv64 machine-mode firmware (SBI)

The firmware that runs in machine mode under the zedBSD riscv64 kernel and
offers it the RISC-V Supervisor Binary Interface 2.0.  It is written for the
harts the system builds for without compressed instructions (RV64G), where
the machine has no other SBI implementation.

## What it offers

| Extension | Functions |
| --- | --- |
| Base | all |
| TIME | set_timer |
| IPI | send_ipi |
| RFENCE | remote_fence_i, remote_sfence_vma, remote_sfence_vma_asid |
| HSM | hart_start, hart_stop, hart_get_status |
| SRST | system_reset |
| DBCN | write (at most 32 bytes a call), read (always 0 bytes), write_byte |

Legacy calls and every other extension report "not supported".

It also stands in for registers a hart lacks: reads of `time` (user mode
under `scounteren.TM`) and a shadow `scounteren`.  Every other illegal
instruction goes to the supervisor's own trap vector.  Misaligned loads and
stores are not emulated: their traps go to the supervisor.

Where the hart has `menvcfg`, the supervisor may run `cbo.clean` and
`cbo.flush`, and `cbo.inval`, which is carried out as a flush.

## Memory

| Address | What |
| --- | --- |
| 0x80000000 | the firmware: code, data, and a 4 KiB stack per hart (8 harts) |
| 0x80100000 | the device tree, at most 512 KiB |
| 0x80200000 | the kernel, entered in supervisor mode with the hart number in a0 and the tree in a1 |

The firmware adds a memory reservation of 0x80000000 to 0x80200000 to the
tree.  `link.ld` refuses an image that reaches the tree's place.

On a hart with two PMP entries or more, the first megabyte, the firmware's
own, is closed to the supervisor and user, and the rest is open: every
address, or on the Moonphaser SoC the 64 GiB of its physical addresses, above
which an access faults.  Without two entries they can read and write the
firmware, which it says on the console as it boots; the machine's tree should
then mark it `no-map` under `/reserved-memory`, so that the kernel keeps away
from it.

## Harts

A loader may start every hart at once at 0x80000000 with the tree in a1: one
wins a lottery and boots, the others wait.  A hart whose cpu node has
`enable-method = "spin-table"` is called through its `cpu-release-addr`: the
firmware writes 0 to the second word there, then its entry to the first, and
raises the hart's software interrupt.  The address must be on an 8-byte
boundary and outside the firmware's two megabytes, or the hart is not called.
Harts 8 and above sleep.  A hart that does not arrive within 100 ms is left
out.

A hart asks another by setting bits in the other's record and raising its
software interrupt; while a hart waits in the firmware it serves the requests
made to it.

A hart that traps inside the firmware, or meets an error it cannot go past,
says why once and stops; a trap on the way of saying it stops the hart without
a word.  Such a hart takes no further request but a reset, and `hart_start` of
it reports "failed".  A second trap while it prints gives the console up: from
then the firmware prints nothing and the debug console calls report "failed".
A hart that stops while it holds a remote fence gives it up, and from then
every remote fence flushes everything.  Where a reboot needs a hart 0 that
never arrived or has stopped for good, `system_reset` reports "failed".

## Machines

The machine is described by the device tree: `/memory`, `/cpus` with the
time base, a CLINT (`sifive,clint0` or `riscv,clint0`), an `ns16550a` UART
(the node `/chosen` `stdout-path` names, or the first one where it names none;
where it names another kind of device, the firmware prints nothing), and one of

- `sifive,test0` (QEMU virt): reboot and power off;
- `lumiere,mp1-sysregs` with `lumiere,reset-vector` (the Moonphaser SoC): a
  reboot sends every hart back to the boot ROM, hart 0 last, after it puts
  the SD controller alone through reset.  The GPU and Ethernet are not reset,
  so their DMA must be quiet before a reboot.  Power off is not supported.

The CLINT's `mtime` and `mtimecmp` are read and written as 8-byte accesses.

## Building

The files are built freestanding with
`-march=rv64ima_zicsr_zifencei -mabi=lp64 -mcmodel=medany` (by zcc or clang)
and linked with `ld.lld -T link.ld`; `trap.S` and `trap.c` need distinct
object names.  Two macros exist only for tests and are never set in a product
build: `SBI_TEST_FORCE_SSIP` (tell the supervisor of a timer with SSIP) and
`SBI_TEST_FORCE_WALK` (read an illegal instruction through the page tables
even where `mtval` holds it).
