# The browser's JavaScript JIT

Status: the baseline compiler is on by default on x86_64, arm64 and
riscv64 zedBSD and on x86_64 Linux. The optimizing compiler exists and is off by default.

This document is for anyone about to change the just-in-time compiler of the
browser engine. It says how a function comes to run as machine code, how that
code and the interpreter hand a run to each other, which file does what, and
which rules a change must keep. All paths are relative to
`userland/desktop/libbrowser/`.

## Overview

The engine compiles JavaScript into bytecode. A **code unit**
(`struct vm_code`) is the bytecode of one function or script, and the
interpreter (`vm/interpreter.c`) runs it. The **baseline compiler** turns a
unit that runs often into machine code, instruction by instruction: for each
bytecode instruction it writes either a short fixed sequence (a
**template**) or a call of the C function that runs that instruction.

```text
  interpreter                      counts calls and loop heads of each unit
      |  the unit's budget runs out
      v
  vm_jit_hot  ->  baseline compiler  ->  code region (written, then sealed)
      |
  interpreter loop  ->  vm_jit_run  ->  machine code  <----+
      ^                                   |    |           |  a call or a return
      |                                   |    +-----------+  goes on in the next
      |_______ status, run->pc ___________|                   unit's code
```

The rule everything else serves: **with the compiler on, a script gives the
same result as with it off.** The interpreter defines what each instruction
means; the machine code may only be another way of doing it.

The baseline compiler's code uses the interpreter's frame and keeps no value
of its own between instructions, so a run can leave it, and enter it again, at
the start of any instruction.

In mode 2 the **optimizing compiler** adds, on top of the baseline code,
**versions** of a unit's hot entry points: machine code made from a graph of
the function, typed where the types say so (see [The optimizing
compiler](#the-optimizing-compiler)). A version keeps typed values in its own
frame and writes them back into the interpreter's frame where it leaves.

## Turning it on

The environment variable `BROWSER_JIT` chooses the compilers. When it is not
set, x86_64, arm64 and riscv64 zedBSD and x86_64 Linux run with `1`, and every
other target (Windows among them) with `0` (`VM_JIT_MODE_DEFAULT` in `vm/jit/jit.h`).

To choose for a browser started from the desktop, put a line `jit=0`, `jit=1`
or `jit=2` into `~/.config/keiland/browser.conf` and start the browser again.
The environment variable wins over the file. On Windows only the variable is
read.

| `BROWSER_JIT` | Effect |
|---|---|
| `0` | The interpreter only. |
| `1` | Units that run often get baseline code. |
| `2` | As `1`, and hot functions and loops get optimized versions, typed by what the unit's numbers were seen to be (see [Specialization by the types of numbers](#specialization-by-the-types-of-numbers)). |

There is no build option. The target decides, at compile time, whether there
is a macro assembler for it (`VM_MASM_ARCH` in `vm/jit/masm.h`): x86_64 on
zedBSD, on Linux (not Android) and on Windows, arm64 on zedBSD and riscv64 on
zedBSD. Every other target runs the interpreter whatever the variables say.
`vm_jit_supported()` also asks the operating system layer whether it can give
executable memory.

On Windows each unit's frame is registered with the system's unwinder (see
[Code memory](#code-memory)), but this has only been checked under a compatible
implementation of the system, not yet on Windows itself. If a registration
there were wrong, a structured exception that has to pass script code could not
be relied on: the system would read words of those frames as return addresses,
and it might run a handler that has nothing to do with the exception, return to
a damaged caller, or end the process. A script chooses some of those words, so
a page could influence which handler runs. Until this paragraph is gone, set
`BROWSER_JIT` on Windows only to test the compiler, and only with pages you
trust.

The variables are read once per process, and each heap copies the result
when it is made. A value that cannot be read is ignored, and a number out of
range is brought into range, without a message. Tests and tools can set a
heap's configuration directly with `vm_jit_heap_set_config`.

### Variables that change how code is compiled and kept

| Variable | Default | Meaning |
|---|---|---|
| `BROWSER_JIT_BASELINE` | 100 | Calls of a function before it is compiled. |
| `BROWSER_JIT_LOOP_WEIGHT` | 8 | Loop iterations that count as one call. |
| `BROWSER_JIT_MAX_WORDS` | `20000,4000` | Largest unit, in bytecode words: baseline, then the optimizing compiler's graphs. |
| `BROWSER_JIT_CODE_MAX` | 16 MiB; 8 MiB on machines with 2 GiB or less | Code memory of a heap. Takes `K` and `M` suffixes. |
| `BROWSER_JIT_SEAL_BYTES` | 16384 | Written code that is enough to seal it. |
| `BROWSER_JIT_SEAL_MS` | 50 | Time after which written code is sealed. |
| `BROWSER_JIT_SEAL_MISSES` | 512 | Attempts to run unsealed code after which it is sealed. |
| `BROWSER_JIT_FLUSH_GAP_MS` | 1000 | Shortest time between flushes of a full region; it grows when flushes repeat. 0 flushes a full region at the next chance, so that the flushes follow from the code written alone, not from the time it took. |
| `BROWSER_JIT_WASM` | 0 | 1 compiles WebAssembly's functions too (see *WebAssembly's units*). |
| `BROWSER_JIT_WASM_TASK_WORDS` | 30000 | Bytecode words of WebAssembly's units that one task compiles (0: no limit). |
| `BROWSER_JIT_WASM_SHARE` | 50 | Share of the code memory, in percent (1 to 100), that WebAssembly's code may take. |

| Variable (mode 2) | Default | Meaning |
|---|---|---|
| `BROWSER_JIT_OPT` | 1000 | Calls (of `BROWSER_JIT_LOOP_WEIGHT` loop iterations each) that an entry point counts before its version is made. |
| `BROWSER_JIT_DEOPT_MAX` | 8 | Exits for a value of the wrong kind after which a version is given up and made again. |

`BROWSER_JIT_VERSIONS` is read and kept for the optimizing compiler; an entry
point has one version.

### Variables for testing and looking inside

| Variable | Meaning |
|---|---|
| `BROWSER_JIT_EAGER=1` | Compile a unit at its first call. |
| `BROWSER_JIT_STRESS_EXIT=N[,seed]` | Compile about one instruction in N as an exit to the interpreter, and refuse one entry into machine code in N. In a version, force about one typed operation in N to leave; a version given up for these exits is made again with other ones, and the ninth has none. |
| `BROWSER_JIT_OPT_ASSUME=0\|1\|2` | For a number's instruction with no type record, assume nothing (0, the default), int32 operands and results (1) or numbers (2). |
| `BROWSER_JIT_CALL_FAR=1` | Emit the far form of calls of C functions. |
| `BROWSER_JIT_OPT_C=all\|name,...` | In a version, do the typed operations named (all of them) by their C functions, not by machine code. The names are those of the intermediate code's dump (`add_int32`); an unknown or empty name leaves the set empty. |
| `BROWSER_JIT_IR_ONLY=1` | Build the intermediate code of hot units; make no machine code. |
| `BROWSER_JIT_IR_ONLY=2` | Make no machine code; at each loop head, overwrite the registers the liveness analysis calls dead with a poison value. |
| `BROWSER_JIT_VERIFY_IR=1` | With `BROWSER_JIT_IR_ONLY=1` or in mode 2, check every flow and graph built; in mode 2, also count an exit of an operation that added nothing to the type record. |
| `BROWSER_JIT_DUMP=dir` | Write the machine code of each unit, with a text listing and a `perf` map, into `dir`; with `BROWSER_JIT_IR_ONLY=1`, the intermediate code as text. |
| `BROWSER_JIT_MEASURE=1` | Only count what the compilers would be offered; compile nothing. |
| `BROWSER_JIT_STEP_HIST=1` | Count, per opcode, the exits to the interpreter and the calls of instruction functions; printed to standard error when the heap is released. |
| `BROWSER_JIT_TIME=1` | Time the compilations. |
| `BROWSER_JIT_REGION_FAIL` | Make a code memory operation fail, for tests (`VM_JIT_FAIL_*` in `jit.h`). The values 6 to 8 are failures of the system's unwind table and do nothing in a build without one (`VM_MASM_UNWIND` not defined). |

The counters of the compilers appear among the engine's statistics under
names that begin with `js.jit.`.

## The files

| File | Responsibility |
|---|---|
| `vm/jit/jit.c`, `jit.h` | Configuration, the per-heap and per-unit state, the budget, and `vm_jit_hot`, where a hot unit goes. |
| `vm/jit/baseline.c`, `baseline.h` | The baseline compiler's driver, the dispatcher `vm_jit_run`, the way from one unit's code into another's, and the helpers templates are written with. |
| `vm/jit/baseline-control.c` | Templates of moves, constants, jumps, the loop head, call and return. |
| `vm/jit/baseline-raw.c` | Templates of WebAssembly's moves, constants, branches, plain integer operations and comparisons, and the step that has the interpreter's code run any other of its instructions. |
| `vm/jit/baseline-raw-number.c` | Templates of WebAssembly's integer multiplications, divisions, remainders, rotations and i64 shifts. |
| `vm/jit/baseline-raw-float.c` | Templates of WebAssembly's floating-point arithmetic, square roots, comparisons, minimum, maximum, abs, neg, copysign, roundings and conversions. |
| `vm/jit/baseline-raw-memory.c` | Templates of WebAssembly's loads, stores, memory size and globals. |
| `vm/jit/baseline-number.c` | Templates of arithmetic, bit operations, comparisons and tests. |
| `vm/jit/baseline-property.c` | Templates of named property and global instructions. |
| `vm/jit/property.c`, `property.h` | The short C functions those templates call: what the instruction's inline cache answers, else its cached read or write. |
| `vm/jit/call.c` | The short C functions of CALL and RETURN: the frame pushed or popped and the code to go on in, else the instruction's own function. |
| `vm/jit/masm.c`, `masm.h` | The macro assembler's part that is the same on every machine: buffer, labels, fixups, call sites. |
| `vm/jit/masm-x86_64.c`, `masm-arm64.c`, `masm-riscv64.c` | Instruction encoding and register assignment of each machine. |
| `vm/jit/abi.h` | `VM_JIT_ABI`, the calling convention between C and machine code, and what a C function that machine code calls may take and give. |
| `vm/jit/masm-check.c` | The assembler's self-test: every operation run against C. |
| `vm/jit/jit-region.c` | The code region: reserve, place, seal, flush, release. |
| `vm/jit/jit-observe.c` | Dumps, the `perf` map and the histogram. |
| `vm/jit/ir.h`, `ir.c` | The intermediate code and its storage. |
| `vm/jit/ir-ops.c` | One table of what each opcode reads, writes and may do. |
| `vm/jit/ir-flow.c` | Basic blocks and liveness. |
| `vm/jit/ir-build.c` | Builds a graph from a flow. |
| `vm/jit/ir-type.c` | Specializes a graph by what the unit's numbers were seen to be. |
| `vm/jit/ir-verify.c`, `ir-walk.c` | Check a flow and a graph. |
| `vm/jit/ir-mode.c` | The modes of `BROWSER_JIT_IR_ONLY`. |
| `vm/jit/ir-dump.c` | A flow and a graph as text. |
| `vm/jit/typed.c`, `typed.h` | The typed operations: a table and a C function for each. The specialization and the verifier read the operands and the result of each from the table. |
| `vm/jit/typed-direct.c` | The typed operations as machine code, which a version has in place of the call of the C function. |
| `vm/jit/opt.h`, `opt-slots.c` | Where a specialized graph's values are held in machine code, and the plan of every move and exit. |
| `vm/jit/opt-lower.c` | The machine code of a version, from a graph and its plan. |
| `vm/jit/opt-leave.c` | `vm_jit_leave`, where a version's values go back into the frame. |
| `vm/jit/opt-run.c` | When a version is made, where it is entered, and what its exits do to it. |
| `vm/interpreter.c`, `interpreter-run.h` | The interpreter, the function that runs each instruction on the machine code's behalf, and what the two share. |
| `vm/arith.h` | Number operations shared by C code. |
| `base/os-system.h` | The operating system calls for code memory (`wb_os_code_*`). |

## How a unit gets compiled

**The budget.** Each unit has a countdown, `jit_budget`. A call of the
function takes the loop weight from it (`interpreter_push`, or `vm_jit_call`
for a call it makes itself); each loop head
(the `VM_OP_LOOP_HINT` instruction) takes one. When it goes below zero, the
interpreter calls `vm_jit_hot`. With the defaults that is the hundredth
call; loop iterations count against the same budget, so a single long call
gets there after about 800 of them. With the compiler off the budget is set
out of reach.

**Compiling.** `vm_jit_baseline_hot` compiles the unit, places the code in
the heap's code region and links its calls. A unit is left to the interpreter
if the machine has no assembler, if it is not compiled yet (`VM_CODE_LAZY`),
if it works on raw numbers (`VM_CODE_RAW`) and is not one of WebAssembly's
units as below, if it is empty or longer than the
limit, or if an instruction has neither a template nor a function of its own.
Such a refusal is remembered. A shortage of memory is not: the unit is tried
again after a longer and longer wait.

**Sealing.** Code cannot run until its pages are sealed, that is, made
executable and no longer writable. The region seals in batches, so a unit
compiled at a call may go on in the interpreter for a while. A unit whose
loop is waiting has the region sealed at once.

**Entering.** A function that has code is entered through `vm_jit_run` the
next time the loop looks at its frame, or straight from the machine code that
calls or returns to it. A unit that became hot at a loop head moves into the
machine code in the middle of that call (on-stack replacement).

`vm_jit_hot` creates no cell, never starts a flush and never fails: whatever
goes wrong, the interpreter can run on.

## WebAssembly's units

With `BROWSER_JIT_WASM=1` and a baseline compiler in effect, the units of
WebAssembly's functions (`VM_CODE_WASM`: raw numbers and references,
`vm/raw.h`) count against the same budget and are compiled like JavaScript's.
Their frames are the interpreter's, so a run can move between it and machine
code at the head of any instruction. A unit of more than 100,000 words
(`VM_JIT_RAW_MAX_WORDS`), or one the module has not compiled yet, is left to
the interpreter.

The meaning of each instruction is in one place, `vm/raw.c`. Machine code has
templates for moves, constants and branches, for `ENTER` of up to 8
registers, the i32 add, sub, and, or, xor and shifts (of two registers or with
an immediate), the i32 and i64 comparisons and `eqz`, the i64 add, sub, and, or
and xor, the wrap and the 32-bit extensions, `select`, `ref.null` and
`ref.is_null` (`vm/jit/baseline-raw.c`), for the multiplications, divisions,
remainders and rotations of i32 and i64 and the i64 shifts
(`vm/jit/baseline-raw-number.c`), for the f32 and f64 arithmetic, `sqrt`,
comparisons, `min`, `max`, `abs`, `neg`, `copysign`, `ceil`, `floor`,
`trunc`, `nearest` and the conversions between f32, f64 and the integers,
saturating truncations too (`vm/jit/baseline-raw-float.c`), and for the loads
and stores of 1, 4
and 8 bytes, `memory.size` and the globals of numbers
(`vm/jit/baseline-raw-memory.c`). For every other instruction it calls a C
function that runs that one instruction in the interpreter's loop
(`vm_raw_one`). Machine code then goes on at the next one, or, after a branch
table, a call, a return or a trap, leaves through the exit, and the dispatcher
goes on wherever the run is. So machine code traps nothing itself: the C code
decides when an operation traps and what its result is. A division by zero, or
a signed one by -1, goes to a cold path that has the interpreter run it: it
traps with its own words or gives the answer (the remainder by -1 is 0), and
the machines would differ there.

An operation on floating-point values whose result is a NaN gives the one
canonical NaN with the sign clear (`7fc00000` for f32, `7ff8000000000000` for
f64), whatever NaNs went in. This covers the arithmetic, `sqrt`, `min`, `max`,
`ceil`, `floor`, `trunc`, `nearest`, `promote` and `demote`; `abs`, `neg`,
`copysign`, `reinterpret`, loads and stores keep every bit. The rule is in
`vm/raw-float.h`, so the interpreter's copies, the compilers and the machines
give the same bits. The templates do not build a NaN: an arithmetic result, or
a `min` or `max` operand, that is a NaN sends the instruction to a cold path
where the interpreter writes it. A comparison with a NaN is answered by the
templates themselves. A truncation whose number its type does not hold, an
int64 that the machine may have given for one out of range, an unsigned i64
with its high bit set converted to a number, and a rounding of a number of 2^52
or more, an infinity or a NaN go to the cold path too.

A load or a store checks the whole access in 64 bits (the i32 address plus the
unsigned offset) against the size the memory has at that moment, and reads the
memory's bytes anew, so a memory that grew, through this instance or another,
needs nothing. An access that is not wholly in the memory, or, on riscv64, an
address that is not a multiple of the width, goes to a cold path that has the
interpreter run the instruction; nothing is written before the checks. The
unit's constant table holds only addresses that never change while the
instance lives: its memory's and its globals' places.

The loop of `vm_raw_run` is compiled for three uses: the plain loop, which
runs while the variable is unset and pays nothing for the others; the loop
that counts budgets and offers frames to machine code; and one instruction.

A large module can make many units hot at once, so what is compiled of them is
limited. One task of the agent compiles their words only up to
`BROWSER_JIT_WASM_TASK_WORDS`: after that a unit that becomes hot stays with
the interpreter and is looked at again after one new unit's budget, so that the
next task compiles it, and a unit put off three times is compiled all the same,
so that a task that computes for seconds does not stay slow. The count is of the
words compiled before, so a task's first unit is compiled however large it is.
Outside a task, and with `BROWSER_JIT_EAGER=1`, there is no limit. Their machine
code takes at most `BROWSER_JIT_WASM_SHARE` percent of the code memory, which
leaves the rest for JavaScript's: past it they are not compiled until a flush,
and the region is not marked full. The limits count words and bytes and read no
clock.

A backward branch in machine code looks first for a request to end the task.
When there is one, its cold path has the interpreter run the branch again,
which sees the request. `BROWSER_JIT=2` makes the same code: these units get
no type feedback and no optimized version.

## The contract between the interpreter and machine code

### One frame for both

A frame is `FRAME_HEADER` words (caller, return point, function, result,
`this`, argument count, `new.target`) followed by the unit's registers, on
the realm's value stack. Machine code reads and writes the same registers as
the interpreter; the collector walks the same frames
(`vm_interpreter_trace_stack`) and cannot tell which of the two is running.

The run itself is a `struct interpreter`: the realm, the current frame's
base, `pc`, the unit and the result.

### Registers

Machine code is entered as `entry(run, registers, consts, target)` and keeps
four fixed values in machine registers that the called C functions preserve:

| Name | Holds |
|---|---|
| `RUN` | The `struct interpreter`. |
| `REGS` | The first register of the frame. |
| `CONSTS` | The unit's table of constants. |
| `TAG` | The tag of int32 values. |

Everything else is a temporary that lives inside one instruction. None of the
four is a cell of the heap.

Each machine's file of the macro assembler chooses the registers. The x86_64
one writes for two calling conventions, which share the fixed registers
(`rbx`, `r12`, `r13`, `r14`, all kept by a called function) and `T0` to `T2`:

| | System V | Microsoft x64 |
|---|---|---|
| `T0` (`RET`), `T1`, `T2` | `rax`, `rcx`, `rdx` | the same |
| `T3`, `T4`, `T5` | `rsi`, `rdi`, `r8` | `r8`, `r9`, `r10` |
| `F0` to `F3` | `xmm0` to `xmm3` | the same |
| The assembler's own | `r10`, `r11`, `xmm15` | `r11`, `xmm5` |
| Arguments of a call | `rdi`, `rsi`, `rdx`, `rcx` | `rcx`, `rdx`, `r8`, `r9` |
| Never touched | `r9`, `r15` | `rsi`, `rdi`, `r15`, `xmm6` to `xmm15` |

The native frame, from the stack pointer upwards, holds two scratch slots of
8 bytes and then the locals a unit has taken. In the Microsoft convention the
32 bytes every called function may write (its shadow space) lie below them:

| From `rsp` | System V | Microsoft x64 |
|---|---|---|
| Shadow space | none | 0 to 31 |
| Scratch slots 0 and 1 | 0, 8 | 32, 40 |
| Local `i` | 16 + 8 `i` | 48 + 8 `i` |

A fifth argument of a call in the Microsoft convention would lie where scratch
slot 0 is, so a call takes at most four.

Windows unwinds the stack through a unit by the shape of its code, which gives
the Microsoft convention two rules:

- The entry sets `rbp` after its pushes and after the `sub` that takes the
  frame (the System V entry does it right after the push of `rbp`). `rbp` then
  gives the whole frame back wherever the locals have moved `rsp` to.
- A unit holds no `jmp` with a 32-bit displacement that leaves the unit, none
  that goes back to the unit's first byte, and no `jmp` to a register with a
  REX.W prefix: the unwinder reads all three as the end of an exit. Nor does a
  unit hold a `jmp` through memory. Code leaves a unit by a call, or by
  `jmp rax` without that prefix. A unit that broke this would be unwound as if
  its frame were gone already, whatever is registered for it.

The data that describes the entry (`vm_masm_unwind`) is the same 20 bytes for
every unit. It has to be: machine code goes on from one unit into another
within the frame the first one built, and the unwinder reads the data of the
unit it finds the code in. An entry that pushes another register therefore
changes for all units at once, with the data.

### The dispatcher

`vm_jit_run` decides, at the top of the interpreter loop, whether the current
frame runs as machine code. It asks `jit_bl_at`, which changes nothing, and
acts on the answer (returning 0 leaves the run and the status as they were):

| `jit_bl_at` finds | What `vm_jit_run` does |
|---|---|
| no code of the region's current generation | Returns 0: the interpreter runs the frame. |
| code that went with a flush | Gives the unit the budget of a new one, clears the mark and returns 0. |
| `run->pc` is not the start of an instruction (not expected) | Counts it and returns 0. |
| code not sealed yet | Counts the miss (enough of them seal the region) and returns 0. |
| an instruction the code only leaves to the step | Reports `INTERPRETER_STEP` without entering. |
| an entry the stress of the tests refuses | Returns 0. |
| code to run | Calls the entry at the offset the unit's map gives for `run->pc`. |

### Instruction functions

An instruction without a fast path calls its own function in
`vm/interpreter.c`, listed in `interpreter_ops[]`. It takes the run and the
instruction's operands, runs the instruction at `run->pc` and does not
advance `run->pc`. What it returns decides what the machine code does:

| Status | Meaning |
|---|---|
| `0` | Done. Go on with the next instruction. |
| `INTERPRETER_JUMP` | Done; take the instruction's jump (the `for`-`in` and `for`-`of` steps). |
| `INTERPRETER_AGAIN` | The run is now in another frame or place. Go on in the code of that frame, or leave with `0` when it has none to enter. |
| anything else | Leave and hand the status to the loop. |

Machine code can also leave with `INTERPRETER_STEP`, which asks the
interpreter to run the one instruction at `run->pc`. What the loop then does
with a status:

| Status | What the loop does |
|---|---|
| `0` | Reads the current frame again and goes on. |
| `INTERPRETER_STEP` | Runs that instruction with `interpreter_step`. |
| `INTERPRETER_DONE` | The entry frame returned: the run is over, successfully. |
| `VM_THROWN` | Unwinds to a handler; without one the run ends. |
| `VM_TERMINATED` or an error number | The run ends and its frames are dropped. |

A template that needs a C function uses `vm_jit_bl_helper` if the function
may throw, collect or run script: it writes `run->pc` first and leaves on a
non-zero status. `vm_jit_bl_helper_plain` is only for functions that do none
of these (`vm_to_boolean`, `vm_strict_equals`, `jit_bl_enter`), and for
`vm_jit_call` and `vm_jit_return`, whose template writes `run->pc` first and
reads their answer (below).

`run->pc` is therefore current at every call that may look at it and at every
exit, not after every instruction.

### The calling convention

Machine code follows the convention of the machine the macro assembler writes
for. The C compiler uses the same one by default everywhere but for the
x86_64 code of Windows, which a build may have to be told to use. So every
function machine code calls, and every type C calls machine code by, carries
`VM_JIT_ABI` (`vm/jit/abi.h`) between the type of the result and the name. It
names that convention there and is empty in every other build.

- Such a function takes at most four arguments, each a pointer or an integer
  of 32 or 64 bits, and gives an `int`, a 64-bit integer, a pointer or
  nothing. Doubles, structures, `bool` and variable arguments are not
  allowed.
- The high half of an `int` result is anything: compare it with
  `vm_masm_branch32_imm`, or leave with it as the status.
- The mark goes on the declaration, the definition and the table or union
  member that holds the function. The compiler then refuses a function
  without it, but only in an assignment; a cast hides the mistake. A
  function's address therefore becomes a number in one place of the
  compilers, `vm_jit_bl_callee`, and one of the assembler's self-test,
  `check_address`, after an assignment to the member of its type.

### Calls and returns

The templates push and pop no frame; C functions do. CALL and RETURN call the
short functions `vm_jit_call` and `vm_jit_return` (`vm/jit/call.c`), which go
straight from one unit's code into another's when the other may be entered:

- `vm_jit_call` pushes the frame itself for a bytecode function of the same
  realm whose unit is `ready_call`, when the task is not asked to end, the
  unit's budget covers a call, and the frame fits both the stack's capacity and
  what is committed of it. The header's layout is `interpreter_push`'s.
- `vm_jit_return` pops it when the caller is not the run's entry frame, the
  frame is no construction, the caller's unit is `ready` and the instruction
  after its call has machine code of its own (not the step's).

Each returns the machine code to go on in (a version of the first instruction
when one is linked to the calls) and leaves the frame's registers and the
constant table in the native scratch slots; the unit's `go` sequence enters it
with `vm_masm_enter_unit`, without the dispatcher or `jit_bl_enter`. Every
other case runs the instruction's own function (`vm_jit_op`), which does what
the interpreter does, and the short function returns its status in place of
the address. The two share one value: a status is smaller than
2^`VM_JIT_BL_STATUS_BITS` in magnitude (a native's status outside that range
becomes `EIO`), and no code address is that small. A status of 0 goes on with
the next instruction, `INTERPRETER_AGAIN` goes to `enter`, any other leaves
the code.

`ready` and `ready_call`, in the unit's `struct vm_jit_baseline`, hold the
region's generation in which the sealed code may be returned to and called; 0
is none. `jit_bl_ready` sets them after the seal, never under the stress of
the exits, and `ready_call` only for a unit a call may enter (not a class's
constructor, a generator, an async function, a lazy unit, one that uses
`arguments` or raw numbers, or one whose first instruction the code only
leaves to the step). They are part of the machine code's record and go with
it, and a flush or a disabled heap moves the generation on, so they never
point at old code.

The short ways allocate nothing, collect nothing and throw nothing, and the
pushed frame is whole before anything that could.

Construct and the other instructions run their own functions. A function that
pushes the frame of a bytecode function of the same realm, or returns to a
caller's frame, reports `INTERPRETER_AGAIN`, and so does a loop head's when
the compilers say to look at the frame again. The unit's way out for a status
then goes, not back to the loop, but to its `enter` sequence. That asks
`jit_bl_enter` about the frame now running. Its short way, which most such
moves take, is a unit whose baseline code is sealed and of the region's
generation, with no stress: the
version of the unit's first instruction at `run->pc` 0 (kept in the versions'
`called` field, as a loop head's link is kept in its table), else the baseline
code of `run->pc`, whose loop head jumps into its own version. Anything else is
left to `jit_bl_at`. When there is code to run, `vm_masm_enter_unit` loads
`REGS` and `CONSTS` of that code (`RUN` and `TAG` are the same for all) and
jumps to it. The native stack does not grow: whichever unit leaves last returns
from the call `vm_jit_run` made into the first. Otherwise the code returns `0`,
and the loop reads the frame and asks `vm_jit_run`, which gets the same answer
and acts on it.

So the code goes on directly only where the table above says "code to run"; a
flush and a disabled heap both move the generation on. A callee compiled by
this very call may not be sealed yet, and then the interpreter runs it.

Native functions, functions of another realm, generator and async functions
and exotic callables are called inside the instruction's function, which
reports `0`. A return from the run's entry frame reports `INTERPRETER_DONE`,
which leaves the code.

### Exceptions

A status of `VM_THROWN` leaves the code. `interpreter_unwind` finds the
handler from `run->pc` and the unit's handler table, exactly as for an
interpreted frame, and the dispatcher may enter machine code at the handler.
The compiler checks that every jump target and every handler position is the
start of an instruction.

### Loops and stopping a script

The loop head's template looks at the agent's `terminate` request and at the
budget. If a termination is asked for, or the budget would run out, it calls
the instruction's function, which goes through `interpreter_loop_head`: that
polls for termination and offers the unit to `vm_jit_hot`. A loop in machine
code can therefore be stopped, like one in the interpreter; so can calls that
stay in machine code, since `vm_jit_call` leaves them to `interpreter_push`,
which polls, once a termination is asked for. In mode 2
the head also has the jump into a version of the loop (below), taken after the
request is looked at and before the budget.

## Templates and the macro assembler

A template is written **once**, against the operations of `masm.h`: virtual
registers (`RUN`, `REGS`, `CONSTS`, `TAG`, temporaries `T0` to `T5`, `RET`,
floating point `F0` to `F3`), loads, stores, arithmetic, branches and calls.
An architecture file only encodes those operations and assigns the registers.
Nothing in `baseline*.c` is specific to a machine.

- `RET` may be the same machine register as a temporary.
- A call destroys the temporaries and the floating point registers.
- An assembler error sticks and is reported once, at `vm_masm_finish`.

Templates exist for moves, constant loads, jumps, the loop head, the
arithmetic, bit, comparison and increment operators, negation, numeric
conversion, equality, `!`, the nullish test, and named property and global
instructions (`get_prop`, `put_prop`, `get_global`, `get_global_typeof`,
`put_global`). Element, environment, call and object instructions call their
functions.

The templates of named properties and globals do not check the inline cache
in machine code: each calls a short C function (`property.c`) with the
instruction's cache entry, whose table is made once and never moves while the
unit lives, so its address is an immediate of the code. The function answers
what the entry names: a data property of an object, array, function or
promise, up to two prototypes above it; a string's `length`; a write into an
own slot; a declared global lexical; and a data property of the global
object. Such an answer allocates, collects, throws and runs no script (its
only call is the write barrier), and every other case runs the instruction's
cached read or write, which may do all of those. The checks are those of the
interpreter's hit paths in `access.c`, through the same helpers
(`vm_cache_plain`, `vm_cache_global_plain`, `vm_cache_slot` in
`vm/internal.h`), so the layout of an object stays in one place and machine
code has no write barrier. Inline checks would add a few hundred bytes at
every such instruction; the call adds little code, and a hit on an own
property takes about a third of the instructions that the instruction's own
function takes.

The counters `js.ic.global.*` count what the instructions' own functions saw
(the interpreter, and the cached read or write a short function falls back
to); a hit that a short function answers is not counted.

Every other template has a **fast path** in line and a **cold path** after the unit's
instructions. The rules (the comment at the top of `baseline.h`):

- The fast path handles a subset of what the interpreter loop finishes
  itself, and gives the same value, bit for bit.
- Every other case goes to the cold path (`vm_jit_bl_slow`) **before anything
  is written**; the cold path calls the instruction's function, which does
  the whole instruction from the start.
- The result is stored boxed into a frame register before the instruction
  ends.
- An instruction ends by falling through, or by jumping to the start of an
  instruction.
- A conditional branch goes only to a label of the same instruction, to the
  start of an instruction or to a cold path, never straight to an exit.
- A template writes at most `VM_JIT_BL_INSN_MAX` bytes, and a cold path at
  most `VM_JIT_BL_SLOW_MAX`; the driver relies on it to keep branches in
  reach.

## Code memory

Each heap has one region (`struct vm_jit_region`), reserved once and never
moved, near the engine's own code so that calls are short. Memory in it is
committed a chunk at a time:

```text
  [0 ............ sealed)   executable, never written again
  [sealed ......... used)   written, waiting to be sealed (not executable)
  [used ...... committed)   writable, free
```

A page is never writable and executable at the same time. Sealing changes the
protection and flushes the instruction cache.

When the region is full, or much of it belongs to units that are gone, it is
**flushed**: all code is dropped and the generation number advances. Units
keep their state, find that their code is of an old generation and are
compiled again when they become hot. A flush happens only when no script is
running (the outermost exit of the interpreter, or idle time), because a
frame further down the C stack may be inside the code. So a unit's code stays
in place while any script runs, even after the unit is collected.

On Windows the system unwinds a stack by tables: to deliver a structured
exception, and to show a stack in a debugger or a crash report. A region has
one such table, for all of its address range, and it follows the code:

- Whatever writes a unit calls `vm_masm_unwind` after the exit. It puts the
  data that describes the unit's frame after the code, in the same pages, and
  its offset goes to `vm_jit_place` with the code. An offset of 0 means that
  the writer forgot, and nothing is placed. Code that neither moves the stack
  pointer nor calls (a relay of calls, the self-test's constants) passes
  `VM_JIT_UNWIND_LEAF` and needs no entry.
- The unit's entry is added after its calls are linked and before the code is
  sealed, so no code runs without one. If there is no memory for the entry, the
  unit is not used and the region waits as for any shortage.
- A flush drops the pages and then all entries; releasing the region gives the
  table back before the address range.
- A system that cannot take a table, or not take it again after a flush, has
  the compiler turned off for the heap.

Code that wants the whole stack walks it with `RtlLookupFunctionEntry` and
`RtlVirtualUnwind`, as the delivery of an exception does.
`RtlCaptureStackBackTrace` gives the frames of the machine code under Wine but
not all of them on Windows, though the walk goes through them there. Its
documentation does not say that it reads the tables a program adds; that of
the tables says that they serve stack backtraces, and does not name it. Nothing
here depends on it.

The operating system calls are `wb_os_code_unwind_*`; elsewhere they do nothing
and `vm_masm_unwind` writes nothing.

The table brings an exception to the right handler and gives that handler's
function its registers back. It does not repair the engine: `run->pc`, the
nesting depth and the collector's pins are left as they were in the middle of
the script. So **nothing may leave the machine code's frames but a return**:

- C code called from machine code never uses `longjmp` over its frames.
- A heap whose machine code an exception has passed runs no more script. The
  embedder destroys it.

A failure that will not go away (no permission for executable memory) turns
the compiler off for the heap and advances the generation. A passing shortage
of memory only blocks the region for a time.

## Intermediate code and the verifier

The intermediate code is the input of the optimizing compiler. The engine
builds graphs for the versions of mode 2 and, with `BROWSER_JIT_IR_ONLY=1`,
to check and count them; then they are thrown away.

- A **flow** is a unit's basic blocks, their order and the registers alive
  between them. It depends on the code alone.
- A **graph** is made from a flow for one entry (the start of the function,
  or a loop head) in static single assignment form: each value is defined by
  exactly one **node**.
- A node has an operation, a representation of its result (boxed value,
  int32, double, boolean, cell or pointer), marks that say what it may do
  (throw, collect, run script, ...), the classes of memory it touches and,
  where it may leave compiled code, a **state**: the values of the registers
  alive before its instruction.
- What each opcode reads, writes and may do is written once, in the table of
  `ir-ops.c`. A compile-time assertion keeps it as long as the opcode list.
  A row claims the widest effect unless reading the code shows less: a claim
  too wide costs speed, a missing mark gives wrong code.

Generator and async functions, units with exception handlers and a few
instructions (direct `eval`, scope lookup by name and the like) are refused.

### Specialization by the types of numbers

`vm_jit_ir_build` takes an optional record of what a unit's numbers were seen
to be (`struct vm_jit_ir_types`): for each instruction the bits of
`enum vm_jit_ir_seen` (an operand was an int32, another number or no number;
a result of int32s was no int32), and what to assume of an instruction with
no record. The versions give the builder a copy of the unit's type feedback
(`feedback.c`), taken when the graph is built, so that one graph is made from
one reading of the record; the assumption (`BROWSER_JIT_OPT_ASSUME`, nothing by
default) only counts for an instruction whose record is empty. `ir-mode.c`
passes `NULL`, so the graphs of `BROWSER_JIT_IR_ONLY=1` are not specialized.

The record is a byte for each kind, written by the baseline code and the
instructions' functions of a unit in mode 2, by the step for an instruction the
code left to it, and by the exit of a version when an operation of int32s gave
no int32 (which the step, seeing only the operands, cannot). Bytes are only
ever set. So an operation that exits without being forced adds to the record a
kind the version's copy lacked, and the version made again differs: one
instruction goes from int32 operations to double operations to the generic form
and stops there, which bounds how often a version can be made and given up for
it. An entry point also has a limit of its own on rebuilds, for a version has
many instructions and they may widen at different times; once it is spent, one
more version is made without types (see [The optimizing
compiler](#the-optimizing-compiler)). With `BROWSER_JIT_VERIFY_IR=1`, an exit of
an operation that added nothing to the record is counted
(`js.jit.opt.exit.stale.count`).

With a record, `ir-type.c` turns an arithmetic, bit, comparison or equality
instruction on numbers alone, and `!` of its results, into **typed
operations** (`typed.h`) on int32s, doubles and truths. A **check** takes a
boxed value in, once in a block, and leaves compiled code at its state when
the value is of another kind, as an int32 operation does when its answer is no
int32. Phis are typed once all the blocks are made: int32 and double join into
double, other mixes stay boxed, and a check on a typed phi is folded away or
becomes a conversion. A typed node that nothing needs is taken out, but never
a check of a boxed value for being unused: leaving there lets the interpreter
run the value's conversion (`valueOf` and the like). Each typed operation has
a C function in `typed.c` that says what it means. A version's code has some of
them as machine code in its place (`typed-direct.c`): the checks of an int32,
of a number and of a boolean, the conversion of an int32 to a double, the sum,
difference, product and negation of int32s, their bit operations and shifts,
their `<`, `<=` and `===`, the four operations, `<` and `<=` of doubles, the
truth of an int32, the other truth, and the boxing of an int32, of a double
and of a truth; it calls the function for every other one (the int32 of a
double or of a wrapped number, the remainders, the negation, `===` and truth
of doubles). Either way the operands come from the
frame or the plan's slots, or are constants, and the result goes to its slot,
only past the exit of an operation that left. The machine code gives the
function's answer for every input; `BROWSER_JIT_OPT_C` keeps an operation on
its function.

### The verifier

The verifier does not trust the builder. `ir-verify.c` recomputes the
liveness and the dominators, and checks the representations, the states, the
number of each node's arguments, that no exit would have the interpreter
repeat an effect or miss one, and that no check was taken out unless the
typing of a phi made it needless. `ir-walk.c` follows the instructions again
to check that each state and argument is the value the register holds, only
for a graph as the builder made it, not a specialized one. Both read the
opcode table, so neither sees a mistake in the table itself. A violation is
counted, and the first one is printed to standard error. Two rules of the
list are checked by nothing yet: a pointer into a cell stays in its block, and
a slot is touched only under a shape guard.

## The optimizing compiler

In mode 2, a unit whose baseline code is sealed counts down its budget on.
The first time it runs out, the unit only gets a budget
(`BROWSER_JIT_OPT` x `BROWSER_JIT_LOOP_WEIGHT`). After that, each time it runs
out, the **entry point** it ran out at (the unit's first instruction for a
call, a loop head else) gets a row, at most eight a unit, the first ones that
came. The row is charged what the unit counted since the last time, and when
it has counted `BROWSER_JIT_OPT` calls, a **version** is made: the graph of
that entry, specialized, its plan (`opt-slots.c`) and its machine code
(`opt-lower.c`), placed in the same code region as the baseline code.

The dispatcher enters a row's version once it is sealed, at calls, loop heads
and returns alike; every other instruction runs in the baseline code. A
version that waits for its seal is looked after when its unit's budget runs
out again: at a loop head the region is sealed at once, at a call it counts as
a miss of unsealed code, as the dispatcher counts one for baseline code, so
that `BROWSER_JIT_SEAL_MISSES` of them seal the region. The same look makes the
machine code's own ways into the version (the link below, the short way of
`jit_bl_enter` and `vm_jit_call`); between the seal and that look, a call from
machine code goes into the baseline code.

**The link of a loop head.** A loop head of the baseline code goes into the
loop's version by itself, so that neither the dispatcher nor a hot unit is
needed each time round. In mode 2, the head's template has an entry of the
unit's constant table that is 0 until a version of that loop is sealed and then
points to the version (`vm_jit_baseline_link`, in `baseline.c`). When it is not
0 the code counts the entry, puts the registers and the version's constants
into the two scratch slots and jumps to the version's address, in the frame the
baseline code has (every unit builds the same one). It does not write
`run->pc`: a version never reads it, and writes it itself before each call that
may look at it and at each exit.
A version of the first instruction is not linked into code but kept in the
unit's `called` field, which the entrance of a call reads. A version given up
is unlinked (0 again, or `called` NULL) before anything else is done with it,
and a flush throws away the code, the versions and the table together. The
stress (`BROWSER_JIT_STRESS_EXIT`) links nothing, for it refuses entries at the
dispatcher that a jump from the code would go around.

**Leaving.** Where a typed operation cannot take its operands (or at a loop
head, when the script is to stop), a version calls `vm_jit_leave`, which
writes its values back into the frame and returns `INTERPRETER_STEP`: the
interpreter runs that instruction. When the operation gave a number that no
int32 holds, the exit also writes that into the type feedback (not an exit the
stress or a test forced); the operands the dispatcher records before the step.
After `BROWSER_JIT_DEOPT_MAX` such exits a
version is given up, and the entry point counts again, twice as long each
time; after the third rebuild it gets one more version made without types,
which no operation leaves (and after that one, were it ever given up, no
other). A unit the compiler does not
take (handlers, a generator, too long) is never looked at again, an entry
whose graph is too large is refused, and a shortage of memory only makes the
row wait longer.

**Lifetime.** A version that is given up is only taken out of its row: a frame
further out may still be in it (a getter can run the same function again). Its
code and tables stay until the code region drops its contents (a flush) or the
unit dies.

**Budgets.** A unit keeps a row's budget even with a version at a loop head: the
head's link moves a run of the loop in the baseline code into it, and the
budget is left to count the unit's other rows. A version leaves at a call that
runs in a frame of its own (a native function's goes on in the version); the
call returns to the baseline code, whose next loop head jumps into the loop's
version again; neither that nor a counted exit spends the budget. Only under the
stress, which links nothing, a unit with a sealed version at a loop head has a
budget of 1, so that the next head is where the dispatcher enters it.

**Progress.** Every budget the hot gives a unit with versions is at least 1.
An exit leaves the interpreter at the instruction, which runs before the next
loop head, so a version that keeps leaving at its first loop head (a script
being asked to stop) still lets the script go on. A head looks at the request
before it jumps into a version, so a script asked to stop does not go round
through the link.

The counters `js.jit.opt.*` say what the versions did (`js.jit.opt.bytes` is
the machine code of every version placed, `js.jit.opt.held.bytes` that of the
versions held now, those given up and not yet freed among them;
`js.jit.opt.op.direct.count` and `js.jit.opt.op.call.count` the typed
operations of the versions placed that are machine code and that call their C
functions; `js.jit.opt.link.count` the entries a loop head made by itself, which
`js.jit.opt.enter.count` and `js.jit.enter.count` include, so that a return to a
linked loop head adds 2 to `js.jit.enter.count`: the baseline code's entry and
the version's); with them,
`js.jit.hot.count` and `js.jit.osr.count` count only units with no rows (for
`osr`, none after the hot that moves the unit's loop into the machine code).

## Rules to keep

### The garbage collector

The collector must find, and may move or extend, every object a script can
reach. See [script values in the browser's C
code](browser-script-values.md) for what that asks of C functions, including
those machine code calls.

- **Values live in the frame.** Every value that outlives an instruction is
  in a frame register, boxed.
- **No cell address is kept** in a machine register across instructions, in
  the code or in the constant table. A script's constants are read from
  `code->constants` when the instruction runs.
- **No template stores into a cell today.** Templates write only frame
  registers, `run->pc`, the unit's budget, the frame's scratch slots and a
  count of the heap's (the loop head's link), so machine code has no write
  barrier. A template that stores into a cell must apply the barrier, and the
  barrier sequence, with its test for values that are not cells, must be one
  function that all such templates use.
- **One place computes where a slot or element is.** A template or node that
  reaches into an object must get the address from one function, after
  comparing the object's shape (or the equivalent mark of an array), so that
  a change of object layout is a change in one place. The same holds for any
  other field read straight from a cell: one function for each type of cell.
- **Different addresses do not prove different objects.** `===` in machine
  code compares constants by their bits and passes two cells to
  `vm_strict_equals`. Keep it that way, or put the slow path in one function.
- **No barrier is removed as redundant.**
- A sequence that concerns the collector, the status, `run->pc` or the
  write-back of a result is written in one helper, not by hand in each
  template.

The comment in `ir.h` states the same rules for the lower-level nodes that
later passes add.

### Going from one unit to another

- **The loop's locals are stale once machine code has run.** When
  `vm_jit_run` returns 1, the `code`, `words`, `constants`, `registers` and
  `pc` of `interpreter_loop` are those of the frame it offered. The run may
  now be in another unit, and the first one may have been collected. Use none
  of them until it is read from `run` again. For the same reason `vm_jit_run`
  reads no `baseline` or `state` of the unit after it has entered the code.
- **Nothing makes a cell between a frame's move and the jump.** After a
  return, the code still running belongs to a unit whose frame is popped, and
  it reads nothing of that unit's tables.
- **Every unit's native frame has the same shape** (saved registers, size,
  scratch slots), which the jumps need: a prologue change is one for all.
- **Asking has no effect.** `jit_bl_at` writes nothing; whoever acts on its
  answer counts it, once.

### The meaning of values and numbers

The interpreter defines what an operator does. Shared helpers for it are in
`vm/arith.h` (integer results, bit operations, relations), double arithmetic
is written in `vm/interpreter.c`, and `vm_value_number` in `vm/vm.h` decides
how a number is boxed (an int32 when the value is exactly one and not `-0`).

The templates state the same rules again in machine code. A change of any of
these is a change of the templates too: a number boxed by machine code must be
bit for bit the one `vm_value_number` would make, including the canonical
NaN.

### Adding an opcode

1. `vm/bytecode.h`: the opcode, before `VM_OPCODE_COUNT`.
2. `vm/code.c`: its row in `vm_opcodes[]` and any check of its operands.
3. `js/compile.c`: emit it.
4. `vm/interpreter.c`: `interpreter_step`; its function, marked
   `VM_JIT_ABI`, in `interpreter_ops[]` (a unit using an opcode with neither a
   function nor a template is not compiled, and a template's cold path needs
   the function); and `interpreter_loop` if it gets a quick case there, which
   must agree with the step.
5. If it moves `pc` or changes the frame, its function follows the
   `INTERPRETER_AGAIN` and `INTERPRETER_JUMP` statuses above, with `run->base`,
   `run->code` and `run->pc` complete when it returns. If it never goes on to
   the next instruction, `jit_bl_ends` in `baseline.c` says so.
6. `vm/jit/ir-ops.c`: its row. Read the code before claiming less than
   "may do anything".
7. Optionally a template (a case in `jit_bl_template`, a function in
   `baseline-control.c` or `baseline-number.c`) and, for an instruction on
   numbers, a row in `ir-type.c`.

## Checking a change

Correct means the same output, exceptions and side effects as with
`BROWSER_JIT=0`. Run scripts that exercise the change that way first, then:

| Setting | What it exercises |
|---|---|
| `BROWSER_JIT=1` | The default thresholds: moving between interpreter and code, in the middle of loops too. |
| `BROWSER_JIT=1 BROWSER_JIT_EAGER=1` | Every unit compiled at its first call. |
| with `BROWSER_JIT_STRESS_EXIT=N` | Leaving and entering at many instructions. |
| with `BROWSER_JIT_CALL_FAR=1` | The far form of calls. |
| `BROWSER_JIT_IR_ONLY=1 BROWSER_JIT_VERIFY_IR=1` | Flows and unspecialized graphs against the verifier. |
| `BROWSER_JIT_IR_ONLY=2` | That no register called dead at a loop head is read. |
| `BROWSER_JIT=2 BROWSER_JIT_BASELINE=1 BROWSER_JIT_OPT=3 BROWSER_JIT_LOOP_WEIGHT=1 BROWSER_JIT_SEAL_BYTES=0 BROWSER_JIT_VERIFY_IR=1` | Versions made at once, their graphs checked; `BROWSER_JIT_OPT_ASSUME=1` or `2` types instructions that never ran as well, and `BROWSER_JIT_STRESS_EXIT=7` forces exits. |

Combine them with the collector's stress variables (`VM_GC_MOVE`,
`VM_GC_VERIFY` and their relatives) when a change touches values or objects.
A change to an architecture file also needs the assembler's self-test, which
the JavaScript test tool (`js/tool.c`) reaches through its `jitselftest()`
function (`tests/browser-jit-selftest-masm.js`). It runs every operation and
compares it with C, and enters the code through a guard that puts marks in the
registers a C function gives back, so it sees a register or a mode that the
code changes even when the C compiler keeps nothing there. In the Microsoft
convention the C functions it calls are entered through a stub that fills the
shadow space, so it sees code that leaves none. The engine's own tests see
neither. The test counts its calls, and the count is the same on every
machine. An x86_64 machine runs it for both conventions, whatever its system:
`-DVM_MASM_ARCH=2` builds the engine for the Microsoft one.
