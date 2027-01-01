# C compiler toolchain

Status: current

The base system carries its own C compiler, preprocessor, assembler and link
editor. They are written for zedBSD from the language standards, the
processor and ELF ABI documents and the instruction set manuals, and share no
code with any other toolchain. Together they turn C programs into the ELF
objects, executables and shared objects that the kernel and the run-time
loader accept, for three 64-bit targets (x86_64, arm64, riscv64) and four
more (i386, ppc32, ppc64, m68k). The tools are
written in C89 and can compile themselves.

This document describes the parts of the toolchain, how they fit together,
what they produce and what they do not do. Option lists, diagnostics and the
behaviours that the language standards leave to an implementation are in the
manual pages, which this document names but does not repeat. The source is in
[userland/base/cc](../../userland/base/cc/Makefile).

## Programs

One package builds nine programs, all installed in `/usr/bin`.

| Program | Role | Manual page |
| --- | --- | --- |
| `cc` | The compiler driver. Preprocesses, compiles, assembles and links the operands it is given. The language is C17 and the library headers show every name they have, unless `-std=` says otherwise. | `cc(1)` |
| `c89`, `c99`, `c11`, `c17`, `c23` | The same driver, started with the defaults of one revision of the language: that revision is the only one the program accepts, and the library headers show only the names of that revision. `c89` also warns about every extension by default. | `c89(1)`, `c99(1)`, `c11(1)`, `c17(1)`, `c23(1)` |
| `cpp` | The preprocessor on its own: one input file (or the standard input), one output, as the traditional `cpp` command does. | `cpp(1)` |
| `as` | The assembler on its own: assembly text in, an ELF relocatable object out. | `as(1)` |
| `ld` | The link editor on its own: objects, archives and shared objects in, an executable or a shared object out. | `ld(1)` |

The `c17` program is the POSIX utility of that name; the others for later and
earlier revisions are conveniences with the same shape. The six driver
programs differ only in their `main`, which names the defaults to apply
(`driver/ccd_c89.c` and its siblings). An argument `@file` of a driver
program, and of `cpp` and `ar`, is replaced by the arguments written in the
file, by the rules of GCC's response files; `as` and `ld` take no such
arguments. When the file cannot be opened the argument stays an operand, and an
operand that names no file is an error even in a command that would not use it
(`cc -c @missing`), so that a build notices a response file that was not made.

`cc` does not start `cpp`, `as` or `ld`. It calls their code as libraries in
its own process, and the text and the objects it passes between the stages
stay in memory. `cc -S` and `cc -c` write the assembly text and the object
only when the user asks for them. A regular file that `cc` writes is first
written under a temporary name beside its destination and then renamed into
place, so that a failure leaves no half-written file; an output that is a
device, a pipe or a terminal is written directly, because a rename would
replace it. Because no stage is a separate program, there are no files
between the stages, and `cc` reads no environment variable except
`SOURCE_DATE_EPOCH`.

The separate `cpp`, `as` and `ld` are thin `main` functions over the same
code, so that the preprocessor, the assembler and the linker can be used and
tested by themselves, and so that a build system that expects them finds
them.

`cc -v` writes the link as a command line of `ld`. The driver builds that line
together with the options and the inputs it hands to the linker, word by word,
so the line is the link that is done: the words of `-Wl,` and `-Xlinker` stand
in it where they stood among the operands, and `ld` makes the same output from
it. The driver looks up `-l` names itself, so it asks the linker's code, at each
`-l`, whether the words before it (`-Bstatic`, `-Bdynamic`, `--push-state`,
`--pop-state`) leave only an archive. Those words are about the libraries of
the command: when `-Bstatic` is still in force after the last operand, the
driver puts a `-Bdynamic` of its own in the link before the OpenMP runtime and
the default libraries. Only an object that was compiled in the same command has
no file to name; it is written `<memory:name>`.

## Structure

```
              cc  c89  c99  c11  c17  c23          cpp    as    ld
                       driver/                       |      |     |
                          | calls, in one process    |      |     |
     +--------------+-----+------------+-------------+------+-----+
     |              |                  |                    |
   cpp/            fe/ --> ir/ --> cg/ + CPU backend       as/   ld/
 preprocessor   front end  IR   code generator          assembler linker
     |              |                  |                    |     |
     +--------------+------------------+--------------------+-----+
                       lib/  shared code and object model
```

| Directory | Responsibility |
| --- | --- |
| `lib/` | Shared by every part: memory and string buffers, diagnostics with source positions, file access, the response files of a command line (`@file` arguments, `zc_args.c`, which uses nothing else of the library so that the `ar` command builds it too), multi-precision integers and the software floating-point formats used to fold constants, the table of targets (`zc_target.c`), the ELF definitions, and the object model that the assembler writes and the linker reads (sections, symbols, relocations) with its ELF reader and writer. |
| `cpp/` | The preprocessor: translation phases 1 to 4 of the C standard (lexing, directives, macro expansion, `#if` expressions). The front end pulls one preprocessed token at a time; `cc -E` and `cpp` write the same tokens as text. |
| `fe/` | The front end: tokens, types and their layout, scopes, the syntax tree, type checking, constant expressions, initializers and the translation of each function to IR. It reads the sizes and alignments of the types from the target table, and it reports extensions and warnings. |
| `ir/` | The intermediate representation, its verifier, a text form, an interpreter and the optimization passes. It does not depend on the target, except for the properties the target table gives. |
| `cg/` | Code generation that does not depend on the target: the machine-level representation, liveness analysis, linear scan register allocation with spilling, and the frame helpers. |
| `x86_64/`, `arm64/`, `riscv64/`, `i386/`, `ppc/`, `m68k/` | One directory per CPU family. Each holds the calling convention, the instruction selection, the writer of assembly text, the instruction encoder that `as` uses, and the relocations that `ld` applies. |
| `as/` | The assembler: lexing, statements, directives, text blocks (macros and repetitions), symbols and fixups. The syntax of instructions belongs to the CPU's encoder. |
| `ld/` | The linker: input files, symbol resolution, layout, relocation, the dynamic sections, thread-local storage and the output file. |
| `omp/` | The lowering of OpenMP constructs (`parallel`, worksharing loops, reductions, `critical`, `barrier`, `atomic`, `ordered`, `copyprivate`, tasks) to the `__zomp_*` runtime ABI (`omp/om.h`, `omp/om_rt.c`). It is built into the driver programs, though `PP_OPENMP_ENABLED` (`CCD_OPENMP_ENABLED`) is `0`, so `-fopenmp` does not switch it on yet and compiles the program as sequential code. |
| `driver/` | Option parsing, the stages applied to each operand, the default paths of the target, and the `main` of the six driver programs. |

The boundaries between the stages are the ones that matter when something is
added or replaced:

- The preprocessor knows nothing about the language grammar. It hands tokens
  to the front end and macro-expanded text to `-E`.
- The front end produces an IR module and does not know any instruction set.
  The IR does not know the C syntax.
- A CPU backend turns an IR module into assembly text. The assembly text is
  the interface between the compiler and the assembler: whatever the compiler
  writes, the assembler of the same target must read. Parts of the backend
  that the assembler and the linker share (the encoder and the relocation
  code of a CPU) are separate files so that `as` and `ld` need not link the
  rest.
- The assembler produces an object in the shared object model. The linker
  reads that model directly when it takes the objects from `cc`, and reads
  ELF files for everything else.

## Intermediate representation

The IR is the one place where the language is gone and the instruction set
has not yet arrived. Its properties are the ones other stages rely on.

- A function is a list of basic blocks, each ending in exactly one
  terminator, so any `goto` or `switch` can be expressed.
- Values live in typed virtual registers. A register can be assigned more
  than once (the IR is not in SSA form and has no phi nodes), which lets the
  optimizer promote local variables to registers without constructing SSA.
- Integer types have no signedness. The operations carry it: there are
  separate signed and unsigned division, remainder, shift, extension and
  comparison. The floating types are 32 and 64 bit, plus an 80-bit extended
  format used only by x86_64 and a binary128 format used by arm64 and
  riscv64.
- A structure, a union or an array is not a value. It exists in memory, and
  crosses a call as an aggregate described by its scalar leaves (offset and
  type) and the alignment the calling convention places it by, which is all a
  calling convention needs to classify it. That alignment is the natural one of
  the structure or union, which a typedef's `aligned` attribute does not change;
  the alignment of the object, which bounds the accesses to it, is recorded
  apart.
- Stack objects are frame slots; an instruction takes the address of a slot.
- The front end splits the 128-bit integers of `__int128` into 64-bit halves
  before any other stage sees the module, so the optimizer and the back ends
  never see a 128-bit type. In memory and across a call such a value is an
  aggregate of two 64-bit integers, 16 bytes aligned to 16, and division,
  remainder and the floating conversions call the run time.
- The module has a text form for tests and a reference interpreter that
  executes it on the host. Neither is used by `cc` when it compiles.

Optimization is on by default: `cc` and the other driver programs compile as
with `-O1` unless `-O0` is given. `-O0` runs no pass on the IR; every other
level runs control-flow simplification, promotion of scalar locals to
registers, constant folding, copy propagation and removal of dead code. The passes
never remove or reorder an operation that has an effect, and never fold an
operation that would trap at run time. The register allocator runs at every
level; with the optimizer on it also chooses registers so that more copies
between registers become free.

The command line distinguishes `-O2` (also `-O3` and `-Ofast`) and `-Os` (also
`-Oz`) from `-O1`, so that passes can be switched on for them one by one. A
level gives a set of passes (`ir_passes_for`), `-fzcc-pass` and
`-fno-zcc-pass` add and remove single ones, and before optimizing, each
function gets its own copy of the set, or none when `-fzcc-opt-range`
excludes it. The inliner follows the caller's set and the back ends read the
set of the function they compile. `-O2` adds `short-branch` (the two-byte forms
of x86_64 jumps, chosen by the assembler, which always uses them for `.s` and
`.S` files), `push-saves` (x86_64 saves of the preserved registers by push
and pop, at the places the moves used, and arm64 pairing of adjacent
same-class callee-saved registers into `stp` and `ldp`), `slot-share` (below), `const-arith`
(multiplication and division by constants), `wide-copy` (full-width register
moves for narrow copies and truncations so allocation can drop same-register
moves), `drop-extend` (value bit-width tracking to drop redundant extensions
and fold extending loads into single instructions), `place` (on riscv64, after the
frame is laid out, a conditional branch to the following block is inverted so
that the block is reached by falling through), `schedule` (on riscv64, when
`-mtune=` or `-mcpu=` names a CPU whose issue rules `cc` knows, instructions
inside a basic block are reordered), `address` (constant address
offsets folded into accesses on all targets, and base-plus-scaled-index /
arm64 extended-index addressing via `cg_address_find`), `fold-load` (on x86_64,
non-volatile single-use loads folded into their consumer instructions and
comparisons against zero lowered with `test`; on arm64, shifted and extended ALU
second operands and small constant multiplications), `test-branch` (on arm64,
zero comparisons, sign-bit tests and single-bit tests lowered with `cbz`/`cbnz`
and `tbz`/`tbnz`), `rotate` (shift-and-combine bit rotation idioms lowered to
`IR_ROTL` on x86_64 and arm64), `wide-mul` (128-bit multiplication lowered with
`IR_MULHU` and `IR_MULHS` on 64-bit targets with `__int128`), `place-order` (after the other
passes on the IR, basic blocks are reordered to turn branches into fallthroughs,
keep loop bodies contiguous, and put loop tests at the bottom of loops), `compress`
(on riscv64, when the target allows compressed instructions, the assembler encodes
eligible instructions without fixups as 16-bit RV64C instructions and sets
`EF_RISCV_RVC` on objects that contain at least one) and `loop-test` (after the other
passes on the IR, the test of a loop of at most 8 instructions is copied to the
end of the loop, at most twice, so that a round takes one conditional branch);
`-Os` adds these but `loop-test`, which makes the code larger, and also
`size-inline` (smaller inlining limits) and `no-function-align` (functions not
padded to 16 bytes). `-O1` runs none of them, and `copy-target`, `wide-copy`,
`drop-extend`, `address` and `fold-load` are not enabled by any `-O` level yet.
`userland/base/cc/tests/opt-bisect.sh` uses the range and the single passes to
find the file, function and pass that changes a program's behaviour.

`slot-share` lets the frame slots of different C scopes take the same bytes.
The front end records a tree of scopes in each function: a compound statement,
a `for` statement with a declaration, a statement expression, the initializer
of a declaration, and the full expression of an expression statement or of the
first and third clauses of a `for` open one, and each slot and each call names
the scope it belongs to. The left operand of a comma and the operand of a cast
to void open none, because their temporaries live to the end of the full
expression (C11 6.2.4p8). `ir_frame_place` puts the slots of a scope above the
end of its parent's, so only scopes that are not inside each other share; the
code generators and the interpreter place frames with that one function. A
function that calls `setjmp` or a function like it has no scopes, outlining an
OpenMP region drops them, and the inliner gives each copy of a callee slots of
its own in scopes below the scope of the call, dropping after each function the
scopes no slot and no call names. A pass after the front end must therefore
never move a store into a slot out of the slot's scope.

Where the code may only use the general registers (`-mgeneral-regs-only`, and
riscv64 `-mabi=lp64`), `ir_opt_run` does one more thing after the passes, at
every level, `-O0` included. The back end refuses any floating-typed
instruction, so for each function that has one, constants are folded inside each
block, a `float` or `double` constant that is stored is turned into a store of
the integer with the same bytes (as an initializer of a floating member needs),
and the dead code left behind is removed. It runs after the passes because a
store of an integer would no longer match the floating loads that promotion
pairs it with. A function without a floating instruction is not touched.

## Targets

| Target | Calling convention and ELF ABI | `char` | `long double` | Code | CPU level options |
| --- | --- | --- | --- | --- | --- |
| x86_64 | System V AMD64 psABI | signed | x87 80-bit extended, 16 bytes | AT&T syntax; SSE for `float` and `double`; position independent | `-march=` and `-mcpu=` accepted, no effect |
| arm64 | AAPCS64 and ELF for the Arm 64-bit Architecture | unsigned | binary128, through run-time functions | fixed 4-byte instructions; position independent | `-march=` names `armv8-a` to `armv9.5-a`; `-mcpu=` names a core; the code is the same whatever the value |
| riscv64 | RISC-V ELF psABI, `lp64d`; `lp64` (soft float) for code without floating point | unsigned | binary128, through run-time functions | RV64C compressed instructions at `-O2`/`-Os` when allowed; position independent | `-march=` is an ISA string that must include `m` and `a`, and `f` and `d` except under `-mabi=lp64`; `-mcpu=` names a core; `-mcpu=sukuna` and `-march=` without `c`/`zc*` forbid compressed instructions (see "Compressed instructions on riscv64" below) |

All three are LP64 and little endian, with 4096-byte pages, a 16-byte
maximum fundamental alignment and a first address of `0x400000` for a static
executable. The code of these targets is always position independent: a
symbol that may live in another object is reached through the GOT (data) or
the PLT (calls), and a symbol of the same object is reached relative to the
program counter. The default link is a dynamic position independent
executable; `-static` selects a static one. There is no choice of code
model. The linker refuses an output that spans more than 2 GiB less one byte
from its first address, so that every 32-bit relative reference between two
places of the output reaches. Which of the choices of `cc(1)` apply to which
target is stated there.

Further targets (i386, ppc32, ppc64 and m68k) are listed in
`lib/zc_target.c`, which is the single table of their type sizes, alignments,
ELF values and run-time helper functions. They are 32-bit (except ppc64) and
big endian where the CPU is (ppc32, ppc64, m68k). Their default link is
static; m68k has no dynamic link. On i386 a caller keeps `esp` only a multiple
of 4 at a call, as the system's clang and the program start-up do, so a local
or an `alloca` block that wants a stronger alignment rounds its address up.
On targets other than x86_64, `ir_align_slots` pads fixed-size local slots
aligned above 16 bytes (up to 4096) and rounds each `IR_SLOTADDR` result in
IR before instruction selection.

**Compressed instructions on riscv64.** At `-O2` and `-Os` (the `compress` pass),
when the target allows compressed instructions, the assembler compresses eligible
fixed 32-bit instructions from C translation units into 16-bit RV64C encodings,
wraps inline assembly in `.option push` / `.option norvc` / `.option pop`, pads
2-byte alignment gaps with `c.nop`, and sets `EF_RISCV_RVC` on objects that
emit at least one 16-bit instruction. `-O0`, `-O1`, `.s`/`.S` inputs, and direct
`as` invocations emit no compressed instructions. The options can also say that the CPU does
not run them: the last `-march=` does with an ISA string that has neither `c`
nor an extension whose name begins with `zc`, and without `-march=` the last
`-mcpu=sukuna` does (with a `-march=` that has `c`, `sukuna` is an error).
Then the sections that hold code are aligned to 4 bytes (to 2 otherwise), and
assembly text may not bring the instructions in: `.option rvc` and an
`.option arch` item that adds them are errors, as is an instruction that data
leaves off a multiple of four. These rules hold for one run: assembly text
written with `-S` is assembled under the options of the later run. Every
riscv64 object marks in its executable sections where instructions and data
begin, with the mapping symbols `$x` and `$d` of the RISC-V ELF psABI, which
`nm` does not list. The test tool `tests/rvcscan.c` reads them to look for
compressed instructions in objects, archives and linked files; it does not
look into the bytes written as data.

Selecting the target: `--target=` names it by the part before the first
hyphen, and without it the target is the CPU the tools themselves run on. A
build of `cc` may carry default target options for its platform, which are
read as if they stood first on the command line.

## Object files and executables

**Relocatable objects.** `as` and `cc -c` write ELF relocatable files.
The three 64-bit targets use ELF64, little endian, and RELA relocations
(with explicit addends). i386 uses ELF32 with REL relocations, whose addend
is in the place the relocation patches; ppc32 and m68k use ELF32 and ppc64
ELF64, all big endian. Symbols are ordered local first, as the ELF format
requires, and every object marks its stack as not executable.

**Where constants go.** A const object without pointers is in `.rodata`. One
that holds pointers must be written by the loader before it is read only, so
`cc` puts it in `.data.rel.ro`, which `ld` places in the part of a position
independent output that `PT_GNU_RELRO` covers. Only when `-fno-pic` or
`-fno-pie` is the last word of its kind, which says that the position is
fixed, does it go to `.rodata`; an object with a section named by the program
stays there, writable while it holds pointers.

With `-ffunction-sections` or `-fdata-sections`, a function or an object that
names no section goes to one of its own name (`.text.f`, `.data.x`,
`.rodata.x` and so on), so that a linker can drop the unused ones one by one.
String literals stay together in `.rodata.str`. Note that a function called
`boot` or `entry` then lands in `.text.boot` or `.text.entry`, names that a
kernel's linker script may place first.

**What the linker reads.** `ld` takes relocatable objects, archives and
shared objects. The linker indexes an archive by the symbols its members
define: a member is taken when it defines a symbol that is still undefined
and is referenced strongly, by an object or by a shared object that does not
define it (a weak undefined reference takes no member, and neither does a
reference of a shared object that asks for a version of the name, since the
members of an archive define names without one; a
name of hidden, internal or protected visibility is undefined although a
shared object defines it, for the loader could not find it there), and
one archive is searched until it gives nothing more before the next one is,
and the scan repeats until nothing more is taken. An executable exports a
name a shared object asked for, unless its definition is not visible outside
the executable, so that the object finds it at run time, and it is no error
when no archive defines such a name. The names given with `-u`
(`--undefined`), and the entry symbol, count as strongly referenced by the
command line from the first search on, so an archive member that defines one
is taken; a shared object and a relocatable output look for the default entry
symbol only when `-e` (`--entry`) names one, and it is no error when nothing
defines a `-u` name that no input refers to (a weak reference to one counts
as strong). The archives named before a
shared object are searched in this way before the shared object's symbols are
read, and all the archives once more when every input has been read. So of an
archive and a shared object that both define a name, the one named first gives
it, and a name that is first referred to after the shared object is taken from
the shared object; between archives alone the order matters only when two of
them define one name, and they may be put in a group. Of a shared object the linker reads the
dynamic symbol table, and it records the object as a needed library; a shared
object that stands after `--as-needed` is recorded only when an object of the
link refers to one of its names with a reference that is not weak. The order
of the objects and of the libraries does not matter for that decision, which
is taken when every input has been read. `-Bstatic` and `-Bdynamic` say
whether the libraries after them may be shared objects, and `--push-state` and
`--pop-state` keep and bring back this choice with the ones of `--as-needed`
and `--whole-archive`; `-static` is about the whole output. Symbol
resolution prefers strong definitions over weak ones over common symbols,
keeps one copy of a section group, and gives an undefined weak symbol the
value zero (when the output is dynamic and a shared object is among the
inputs, it leaves the name to the loader as a weak import, which is zero when
no loaded object defines it; a weak name of hidden, internal or protected
visibility is always zero in an executable or a shared object). An import has
the binding of the references to it, not of the definition in the shared
object: weak when every reference is weak, global otherwise. A name without a definition is an error in an executable; a
shared object may leave it to the run-time loader, unless `--no-undefined`
(or `-z defs`) asks for every definition.

**What the linker writes.** Besides a relocatable object there are three
kinds of output.

| Output | ELF type | Notes |
| --- | --- | --- |
| Static executable | `ET_EXEC` | Linked at the target's fixed first address. No dynamic sections. |
| Position independent executable | `ET_DYN` with `PT_INTERP` | The default for the 64-bit targets. The interpreter is `/lib/ld.so`, the path of the run-time loader in the running system. |
| Shared object | `ET_DYN` | Carries `DT_SONAME` when `-soname` is given. `cc` supplies the name of the output file when there is no `-soname`; `ld` on its own writes no `DT_SONAME` then. |

With `-r` the linker joins its inputs into one relocatable object (a partial
link), which keeps its relocations and undefined names for a later link. No
shared object can be part of it, so `-l` finds archives only then, as in a
static link. `-s` leaves the debugging sections and the local symbols that no
relocation names out of it; every name other objects can refer to stays.

The linker reads a linker script given with `-T` for a static executable such as
the kernel; without one the layout is fixed. A script decides the whole layout:
which input section goes to which output section (`ld_script_layout.c`), the
addresses and load addresses, the program headers, the script's symbols and its
`ASSERT`s (`ld_script_place.c`). It defines no symbol of its own but
`_GLOBAL_OFFSET_TABLE_` and `__start_`/`__stop_` there. The other script it
reads is a version script (`--version-script`), described next.

**Unused sections.** With `--gc-sections` the linker leaves out every input
section that nothing reaches from the roots (the entry, `-u`, the exported
definitions, the start-up and termination tables, `SHF_GNU_RETAIN`, and with a
script `KEEP` and the names its expressions use), following relocations,
section groups and `__start_`/`__stop_` references (`ld_gc.c`). It runs before
the sections are placed; with a script, after the input descriptions have taken
their sections, so that `KEEP` and `/DISCARD/` apply. Without the option the
output is the same as before.

**Symbol versions.** A version script says, with lists of names and shell
patterns after `global:` and `local:`, which defined names a shared object
exports and which are bound inside it. A script with one node without a name
does only that, and leaves no other trace in the output. A script of named
nodes also gives each exported name the version of its node:

- The output then has `.gnu.version` (`DT_VERSYM`), with one index for each
  dynamic symbol, and `.gnu.version_d` (`DT_VERDEF`, `DT_VERDEFNUM`), with one
  record for each version. Index 1 is the shared object itself and also means
  "no version", which is what an import and a name that no pattern matches
  have; the nodes take the indexes from 2 on in the order of the script. The
  record of a node also names the nodes it inherits from, which has no effect
  on the binding.
- A name written out in full is decided before the wildcards, and the
  wildcards before a lone `*`. Among the nodes the first one that writes a
  name out decides, and the last one whose wildcard matches. This is the
  order that GNU ld and lld share for scripts that both accept. Two nodes that
  claim the same name in full, or both the lone `*`, give a warning. A node
  that is defined twice, one that inherits from a node that is not defined
  before it, and a node without a name beside another one are errors.
- The patterns of an `extern "C++"` block are compared with names that are not
  mangled only. The linker has no demangler; when the shared object defines a
  mangled name that the script does not write out, the link fails rather than
  export the wrong set.

Of the versions of the shared objects it links against, the linker only looks
at whether a reference asks for one (`.gnu.version`), for the archive members
above: the references of its outputs carry no version, and there is no
`.gnu.version_r` (`DT_VERNEED`). The run-time loader binds a reference
without a version to the default version of a name, so an output of this
linker works with a library that has versions, whichever linker made it. In
the other direction, an output of a linker that records versions names the
version it was linked against, and a library refers with a version to the names
it defines itself with one. The run-time loader binds such a reference as
follows:

- It looks through the global scope, an ordered list: the program, the objects
  loaded with it (the preloaded objects, the libraries the program names, and
  then the ones that the preloaded objects and those libraries name in turn,
  breadth first), and then each object opened with `RTLD_GLOBAL` together with
  the objects it needs, breadth first, in the order they joined. For an object
  that `dlopen()` brought in, it then looks through the group of that call: the
  object opened and the objects it needs, breadth first. The loader itself is
  searched last. Within one object a definition of the version comes first; a
  definition of another version never serves.
- A definition without a version serves every reference. The program or an
  `LD_PRELOAD` object therefore replaces a function of a library that has
  versions (`operator new`, for example) without naming the version. A library
  that has lost all its versions still serves the programs linked against them,
  but one that has only other versions does not.
- The names of an object opened without `RTLD_GLOBAL` are not in the global
  scope, so a plug-in does not take the names of a library loaded after it,
  whether its definitions have versions or not.
- `dlsym()` with `RTLD_DEFAULT` looks through the global scope and then the
  group of the `dlopen()` that brought in the object holding the calling code,
  so such a plug-in finds its own names. The C library hands the loader the
  return address for this. When the object the group was opened by is
  unloaded, each member still mapped keeps a group of itself and what it needs.

The layout is chosen to satisfy the kernel's loader and the run-time loader.
The file starts with the ELF header, the program headers and the read-only
sections. The executable sections follow on pages of their own. Next comes
the data that the run-time loader may make read-only after relocation (a
position independent output marks it with `PT_GNU_RELRO`), and last the
ordinary data. No page belongs to two segments, and no segment is both
writable and executable. The program headers that can appear are `PT_PHDR`,
`PT_LOAD`, `PT_INTERP`, `PT_DYNAMIC`, `PT_TLS`, `PT_GNU_RELRO` and
`PT_GNU_STACK`; the last states a readable and writable stack, never
executable, whose size is the stack the program asks for. The size is 1 MiB
by default; `-z stack-size=` can lower it, and a larger value is an error,
because 1 MiB is the most that the kernel's loader accepts.

**Dynamic linking.** The run-time loader binds every symbol when the program
is loaded, so the PLT is a list of indirect jumps through GOT slots, with no
resolver and no lazy binding, and the GOT is a single section. The main
entries of the dynamic table are `DT_NEEDED`, `DT_SONAME` for a shared
object, `DT_RUNPATH` when `-R` was given, `DT_HASH`, `DT_SYMTAB`,
`DT_STRTAB`, the `DT_RELA` (or `DT_REL`) and `DT_JMPREL` groups, the init
and fini arrays when the inputs have them, `DT_FLAGS` with `DF_BIND_NOW`,
and `DT_DEBUG` in an executable. Only the System V hash table is written;
there is no `DT_GNU_HASH`. `ld` accepts `--hash-style=`, `-O` with a level,
`-z now`, `-z relro` and `-z separate-code` and changes nothing because of
them, since the output has one form and always has those properties; `ld.1`
lists every option that is accepted in this way.

**Constructors.** The run-time loader runs the init and fini functions
itself, for the program and for every shared object:

- An object's constructors run after those of the objects it needs, and
  `dlopen()` returns only once they have ended for the object and for what it
  needs: it runs those not yet started, and waits for those another thread
  runs. It does not wait for the calling thread's own constructor, nor when
  threads would wait for each other, nor, at the start of the program, for a
  constructor the starting thread runs of an object loaded with the program.
  The loader lock is not held while a constructor runs or a thread waits; a
  constructor must not wait for the end of a thread that may open a library.
- An object joins the initialization order when its constructors start, and
  `exit()` runs the destructors in the reverse of that order, leaving out an
  object whose constructors still run. In the child of a `fork()`, what
  another thread was starting counts as started and is not finalized.
- `exit()`, which the return from `main` calls too, goes in this order: the
  thread-local objects of the thread that calls it, the `atexit()` functions
  and the destructors of static objects, then the fini functions. The C library
  keeps each thread's list of thread-local objects in the thread's control
  block, not under a thread-specific key, so a program that has used every key
  loses none of them. A thread that ends destroys its objects before the values
  of its keys. `quick_exit()` and `_exit()` destroy nothing.
- The end of the program's last thread is an `exit(0)` that this thread calls
  after its own objects and keys are gone, whichever thread it is. The C library
  counts the threads of the program for this; the kernel ends a process whose
  last thread goes without running anything of it. The library's thread that
  joins detached threads takes itself out of the count when it starts, so it
  keeps no process alive. The one behind `SIGEV_THREAD` stays in it: a program
  that has asked for such notifications gets them after its own threads have
  ended, and ends by `exit()` or `SIGKILL`: the threads that are left block
  every other signal.
- A thread blocks every signal before it leaves the count. A handler that ended
  the thread again would otherwise take it out twice, and `exit(0)` would end
  the process under a thread that still runs.
- One party at a time owns a thread's control block, stack and thread-local
  storage. The creator has them until the thread is in the registry, or, when
  it creates the thread detached, until it queues it. A joinable thread belongs
  to whoever joins or detaches it. A detached one belongs to the library's
  joining thread from the moment it is queued, which only the call that made it
  detached does. A thread never frees or queues itself: its last act in the
  library is to mark its block as ended, and the joining thread takes only
  marked blocks, waits for the kernel to end the thread and frees them. So a
  detached thread that runs for long holds back no other.
- The creator holds the registry's lock from the system call that starts the
  thread until the thread is registered. The thread may run at once, and what
  looks for it, itself included, waits for the lock and finds it.
- A mutex, a read-write lock and a semaphore may be destroyed, and their memory
  given back, as soon as the word that frees them is stored, and a condition as
  soon as it is broadcast. So the thread that releases one reads what it needs
  before that store, and afterwards uses only the address, to wake a sleeper;
  and a waiter leaves the condition's sequence to the kernel once it has freed
  the mutex. The kernel takes a wake of any address: it reads no user memory for
  it, and for a private object the worst outcome of such a late wake is one that
  nobody asked for, after which every waiter looks at its own condition again. A
  process-shared object is found through the caller's mapping instead, and a wake
  without one is refused; so a process lets the call that releases the object
  return before it unmaps its own view, or a sleeper in another process may be
  left asleep.
- A waiter of a private condition remembers a value that is new in the process
  each time, so it is not held by the next condition at the same address; a
  shared condition counts its signals and keeps that gap. A waiter of a
  condition or a semaphore that is cancelled, or leaves a semaphore without a
  count, hands the wake to the next one. Only a barrier's destroy waits, for the
  threads still on their way out of the wait.

**Unloading.** The run-time loader decides what to unload by what can still
reach an object, not by counting references:

- An object stays mapped while one that a handle holds, or one that is never
  unloaded (loaded with the program, `DF_1_NODELETE` or `RTLD_NODELETE`),
  reaches it through what each names (`DT_NEEDED`) and what its references are
  bound to. A lookup with `dlsym()` and the global scope keep nothing, so a
  cycle that nothing outside it uses goes as a whole.
- A thread-local object of a library that has a destructor still to run keeps
  the library mapped too. The C library asks the loader for a hold on it when
  the destructor is registered (`__cxa_thread_atexit_impl`) and gives it back
  after the destructor has returned. Giving a hold back unloads nothing: the
  destructors of the library may join the thread that ends, or `exit()` may be
  running them. The next `dlclose()` that leaves an object without a handle
  unloads the library. A library that is never unloaded needs no hold. In the
  child of a `fork()`, what another thread registered stays held.
- The destructors of the unused objects run one at a time, the one initialized
  last first, without the loader lock; what is used is found again after each,
  and nothing is unmapped until all of them have ended. One thread does this at
  a time, so a `dlclose()` from a destructor or from another thread only drops
  its reference and leaves the object to it. Once `exit()` runs the
  destructors, nothing is unmapped.
- `fork()` takes the loader lock after the `pthread_atfork()` prepare handlers
  and releases it before the parent and child handlers, so that a handler may
  wait for a mutex whose holder calls into the loader.

**Load failures.** What fails while `dlopen()` loads does not end the process:

- The step that fails records the first message and returns; its callers check
  before they go on, and `dlopen()` returns NULL with that message for
  `dlerror()`. While the program starts, the same failure ends the process with
  status 127.
- What a `dlopen()` loads is marked as loading until it has succeeded. On a
  failure all of it is unmapped: it never joins the global scope, none of its
  constructors or destructors run, and `dl_iterate_phdr()` does not list it
  before that.
- There is no lazy binding, so every reference is bound before `dlopen()`
  returns and an undefined symbol is a failure of the load.

**Thread-local storage.** Thread-local variables are described by one
`PT_TLS` segment, placed as [executable thread-local
storage](../specs/executable-tls.md) specifies: variant II on x86_64 and
i386, variant I on the other targets. The compiler chooses an access model
for each variable: local-exec for a variable defined in the same translation
unit, initial-exec for one defined elsewhere, and general-dynamic (a call of
`__tls_get_addr`) in code that may go into a shared object (`-fPIC`,
`-fpic`, `-shared`). A shared object keeps the general-dynamic and
initial-exec sequences and the loader fills the slots they read. In an
executable the linker rewrites sequences, and which it rewrites depends on
the target:

- x86_64 rewrites the general-dynamic, local-dynamic and initial-exec
  sequences of a symbol that the output defines to local-exec, and the
  general-dynamic sequence of a symbol of a shared object to initial-exec.
- arm64 rewrites only the general-dynamic sequence: to local-exec for a
  symbol that the output defines, to initial-exec for a symbol of a shared
  object. An initial-exec sequence is left as it is.
- riscv64 rewrites nothing. A position independent executable keeps the
  general-dynamic sequence and imports `__tls_get_addr`, which the loader
  defines, and a static executable cannot have one (there
  is no `__tls_get_addr` to call), so the link fails.

The size of the TLS block of an executable is limited by the kernel as that
specification says.

**Relaxation.** On x86_64 the linker turns a load of an address through the
GOT into a direct address computation when the symbol is defined in the
output and binds there; `--no-relax` keeps every load.

## Language versions

The compiler reads the revisions of ISO C named by `-std=`:

| `-std=` value | Revision | `__STDC_VERSION__` |
| --- | --- | --- |
| `c89`, `c90`, `iso9899:1990` | C90 | not defined |
| `c99`, `iso9899:1999` | C99 | `199901L` |
| `c11`, `c1x`, `iso9899:2011` | C11 | `201112L` |
| `c17`, `c18`, `iso9899:2017`, `iso9899:2018` | C17 | `201710L` |
| `c23`, `c2x`, `iso9899:2024` | C23 | `202311L` |

`-ansi` is `-std=c89`. The values `gnu89`, `gnu90`, `gnu99`, `gnu11`, `gnu1x`,
`gnu17`, `gnu18`, `gnu23` and `gnu2x` select the same revisions without the
restriction of the library headers, and only `cc` accepts them. Any other
value is an error. In `gnu89` and `gnu90` a `//` starts a comment; in C90 named
as ISO C it is two division operators, as the standard has it, and the first
one that no block comment follows is warned about.

`cc` reads C17 when there is no `-std=`, and `c89`, `c99`, `c11`, `c17` and
`c23` read their own revision. `-std=` with a value that names an ISO
revision, and `-ansi`, make the library headers (which test
`__STRICT_ANSI__`) show only the names of that revision. C11 is read by the
rules of C17; the revisions differ only in `__STDC_VERSION__` and in the name
that diagnostics give. The implementation is hosted: `__STDC_HOSTED__` is 1
in every revision, C89 included.

The language features of each revision, the optional features and the
Annexes that are and are not supported are listed in `cc(1)`. In short, the
compiler translates `_Atomic`, `_Complex`, `_Thread_local` and variable
length arrays, so it defines none of `__STDC_NO_ATOMICS__`,
`__STDC_NO_COMPLEX__`, `__STDC_NO_THREADS__` and `__STDC_NO_VLA__`; it
supports neither the imaginary types of Annex G nor the bounds-checking
functions of Annex K, and it makes no claim for Annex F. The compiler
identifies itself to the library headers, and to programs such as CMake, with
the macro `__ZCC__`; `__ZCC_MAJOR__` and `__ZCC_MINOR__` are the two numbers of
its version. It defines neither `__GNUC__` nor `__clang__`.

## Extensions

The headers of the system, which every program includes, use a few constructs
that are not in the oldest revisions, and so do programs written for other
systems. The compiler therefore accepts a small set of extensions in every
revision. They are the ones the headers need and the builtins that programs
written for GCC and clang often use:

- constructs of later revisions (`long long`, `restrict`, `inline`, `_Bool`,
  `_Static_assert`, unnamed structure and union members, flexible array
  members, a trailing comma in an enumeration, initializers of automatic
  aggregates that are not constant) and, before C23, a label of a block that
  stands before a declaration or the closing brace;
- `__int128` and `unsigned __int128`, with the predeclared type names
  `__int128_t` and `__uint128_t`, on x86_64, arm64 and riscv64, where
  `__SIZEOF_INT128__` is 16. A `switch` on a value of these types, a
  bit-field, an inline assembly operand, an OpenMP loop variable or step, a
  function with OpenMP constructs that uses them, the underlying type of an
  enumeration, the overflow builtins and the result of an `ms_abi` function
  are errors. In C23 a constant of these types gives an enumerator a value
  whose magnitude fits 64 bits (before C23 every enumerator has to fit `int`),
  and a `case` label is converted to the type of the controlling expression,
  with a warning when no 64-bit type holds it;
- `__real__` and `__imag__`, the imaginary constants (`2.0i`), and `~` on a
  complex number, which gives its conjugate. There are no complex integer
  types;
- `__attribute__` with the attributes the system headers use, some of which
  change the code (`packed`, `aligned`, `weak`, `visibility`, `section`,
  `used`, `noreturn`, `alias`, `constructor`, `destructor`, `returns_twice`,
  and on i386 `regparm`) and some of which are read and ignored because they only
  guide the optimizer or a warning. Where a declaration cannot take one of
  `section`, `weak`, `alias`, `packed`, `constructor`, `destructor` or
  `returns_twice`, `fe_builtin_check_place` warns and drops it, or reports an
  error where the program would not link or be placed as written. An attribute that changes the code, the layout, the
  calling convention or the linkage and that the compiler does not carry out
  (`ifunc`, `naked`, `cleanup`, `vector_size`, `mode`, `musttail`, `weakref`,
  `transparent_union` and the others that `cc(1)` lists) is an error rather
  than being dropped, in the `[[gnu::...]]` and `[[clang::...]]` spellings too,
  and `__has_attribute` is 0 for it. One that names a rule of a single processor
  (`stdcall`, `vectorcall`, `aarch64_vector_pcs`) is an error on the targets
  that have the rule and a warning on the others, where it changes nothing;
  `gnu_inline` is an error only on a function that is not `static`, and `target`
  only with a word that takes the floating-point registers away from the one
  function (`general-regs-only`, `no-sse`, `+nofp`) and that no later word
  takes back. `#pragma GCC target`, `push_options`, `pop_options`,
  `reset_options` and `visibility` go from the preprocessor to the front end.
  `visibility push(...)` and `pop` keep a stack of their own, whose top gives
  the visibility to each name with external linkage declared after it for which
  no declaration named one (the attribute comes first). The front end reads the
  words of the other four with the same function and refuses the definition of a function under
  such a word. Both are judged for a `static` function when the unit is
  complete, and only when something reaches it (`mark_reached` in `fe_main.c`
  follows the references of the function bodies), so a header may hold such
  functions for units that do not call them. Any other
  name gives a warning and is skipped. `__attribute__((fallthrough));` and
  `__attribute__((assume(e)));` are statements in every edition (`e` is checked
  and never evaluated), and other attributes may follow a label or stand alone
  as a statement or at file scope without an effect. The standard spelling
  `[[...]]` is read in every edition too, with the meaning it has in C23, while
  `__has_c_attribute` is 0 before C23;
- `__extension__`, the `__builtin_va_*` family that implements `<stdarg.h>`,
  `__builtin_offsetof`, the byte-swap, infinity and NaN builtins,
  `__builtin_alloca` (in the GNU dialect of C89 also a call of `alloca` that is
  not declared, in a hosted program), `__builtin_alloca_with_align` (constant
  power-of-two bit alignments from 8 to 32768 bits, rounding allocations over
  16 bytes upward), `__builtin_launder`, `__builtin_expect` and `__builtin_trap` (the target's
  trapping instruction: `ud2` on x86, `brk #1` on arm64, `ebreak` on riscv64,
  `trap` on ppc, `illegal` on m68k; control never goes on after it),
  `__builtin_debugtrap` (resumable trap via basic volatile `IR_ASM` on
  `x86_64`, `i386`, `arm64` and `riscv64`, falling back to `ir_emit_trap`
  elsewhere), `__builtin_ia32_pause` (`pause` on `x86_64` and `i386` only),
  `__builtin_flt_rounds` (reads `MXCSR` on `x86_64`, `FPCR` on `arm64`,
  `frm` on `riscv64`, and returns `1` on soft float or other targets);
  `__builtin_unreachable` and `__builtin_complex` (the same builtins as
  `__zcc_unreachable` and `__zcc_complex`),
  `__builtin_frame_address` and `__builtin_return_address` (level 0 only, on
  x86_64, arm64 and riscv64; a function that uses the return address is not
  inlined), `__builtin_extract_return_addr` and `__builtin_frob_return_addr`
  (the pointer itself, as a pointer to void, since the return address of
  every target is the address as it is), `__builtin_unwind_init` (the
  prologue saves every register that a call preserves),
  `__builtin___clear_cache` (no instruction on x86; the other targets call
  `__clear_cache`), `__builtin_add_overflow`, `sub_overflow` and
  `mul_overflow` (along with the eighteen typed `__builtin_{s,u}{add,sub,mul}{,l,ll}_overflow`
  forms and the constant-foldable `_overflow_p` forms), and `__builtin_constant_p` (the `int` 1 when the operand
  folds to a constant, 0 otherwise; the operand is never evaluated),
  `__builtin_expect_with_probability` (typed as `__builtin_expect`; the
  probability must be a constant from 0.0 to 1.0, and one outside that range
  or not a number is an error; it is not used),
  `__builtin_assume_aligned` (its value is the pointer, as a pointer to
  void), `__builtin_assume` (the operand is not evaluated),
  `__builtin_prefetch` (the address is evaluated and the hint dropped),
  `__builtin_object_size` and `__builtin_dynamic_object_size` (no analysis
  is made: the constant is the largest `size_t` for the kinds 0 and 1 and 0
  for the kinds 2 and 3, and the pointer is not evaluated), and
  `__builtin_cpu_init`, `__builtin_cpu_supports` and `__builtin_cpu_is` (no
  code; the two queries fold to the `int` 0, so a program takes the code for
  a cpu without the feature);
- the bit-counting and bit-reordering builtins (`__builtin_clz`, `ctz`, `popcount`, `parity`,
  `ffs` and `clrsb`, each with the `l` and `ll` forms, plus fixed-width
  `__builtin_rotateleft{8,16,32,64}`, `rotateright{8,16,32,64}` and
  `bitreverse{8,16,32,64}`), which are expanded into
  branch-free integer operations that every target has and are folded when
  the argument is a constant; and the builtins of the functions of
  `<string.h>` (`__builtin_memcpy`, `memset`, `strlen` and the like) and C
  library functions (`malloc`, `calloc`, `realloc`, `free`, `abort`, `exit`,
  `_exit`, `abs`, `labs`, `llabs`, `printf`, `fprintf` when declared,
  `sprintf`, `snprintf`, `vsnprintf`, `puts`, `putchar`, `strdup`, `strndup`),
  which need no declaration (except `fprintf`) and call the function of the
  same name, except that a `memcpy` or `memset` of constant length is a block
  copy or fill, `abs`/`labs`/`llabs` fold constants, and `abort`/`exit`/`_exit`
  emit `IR_UNREACHABLE` after the call;
- the builtins of the functions of `<math.h>` (`__builtin_sqrt`, `fmax`, `fma`
  and the others, each with the `f` and `l` forms), which need no
  declaration and call the function of the same name; the classification
  macros (`__builtin_isnan`, `isinf`, `isfinite`, `isnormal`, `signbit`,
  `fpclassify` and the comparison macros) and `__builtin_fabs` and
  `__builtin_copysign`, which are made of comparisons and of reading and
  writing the byte that holds the sign bit, with no call, so that they work
  where the library cannot be called; `__builtin_types_compatible_p`, an
  integer constant expression, and `__builtin_choose_expr`, which types only
  the argument it chooses;
- the GNU atomic builtins: `__atomic_load_n`, `store_n`, `exchange_n` and
  `compare_exchange_n`; the generic `__atomic_load`, `store`, `exchange` and
  `compare_exchange`, which move the values through pointers;
  `__atomic_test_and_set` and
  `__atomic_clear` on one byte; the fetch and op_fetch forms of add, sub,
  and, or, xor and nand (nand is a compare-exchange loop); the fences and the
  lock-free queries; and the `__sync_*` operations, with or without a `_1`,
  `_2`, `_4` or `_8` suffix, on an integer or a pointer of those sizes. The
  GNU names move a pointer in bytes, without scaling, as GCC does, convert a
  value of another pointer type or an integer mixed with a pointer with a
  warning, and take any scalar as the weak argument (one that is not an integer
  constant selects the strong exchange). Every operation calls the library for
  an object no instruction accesses: a size other than 1, 2, 4 and 8 bytes, a
  structure, union, array or complex object less aligned than its size, or a
  type that a typedef's `aligned` attribute lowers below its natural
  alignment. The `__sync_*` operations are the exception: they are instructions
  whatever the alignment, as in GCC and clang, since code of both kinds on one
  object would not exclude each other. One function,
  `fe_type_atomic_is_inline`, decides this for the other
  operations, for the operators on `_Atomic` objects and for
  `__atomic_always_lock_free` and `__atomic_is_lock_free`, which look at the
  type of their pointer (a null pointer asks about the size alone). Under every name
  a compare-exchange reads and writes an expected value that is volatile, or
  less aligned than the object, through a temporary, and writes it back only
  when the exchange fails. The GNU fetch
  operations and the `__sync_*` operations without a size in the name refuse a
  `_BitInt` that does not fill its bytes. An undeclared
  `__sync_` name that is none of them is an ordinary function;
- the builtins that the library headers use for `<stdatomic.h>`,
  `<complex.h>` and `<stddef.h>`: the `__zcc_atomic_*` operations (load, store, exchange,
  compare-exchange, the fetch operations, the fences and the lock-free
  query; an add or a subtract on a `_BitInt` that does not fill its bytes, and
  every fetch operation on a 128-bit integer, is a compare-exchange loop, so
  that the value wraps at the width of the type), `__zcc_complex` and `__zcc_unreachable`. These names belong to this
  compiler and are for those headers, not for programs.

Each use is an extension only in the revisions whose standard does not have
the construct. `-pedantic` warns about the first use of each kind, and
`-pedantic-errors` makes every use an error. A token that comes from a system
header is never reported, and neither is a word spelled with two leading
underscores except `__int128`, which names a type that no standard has. The
complete list, with the revisions it applies to, is in the
STANDARDS section of `cc(1)`.

## Libraries and start files

The compiler and the linker find the target's files under the sysroot given
with `--sysroot`. A `cc` that runs on zedBSD may leave it out when the target
is the CPU the system itself runs on, and the root directory of the running
system is used. A `cc` built on another host, and a `cc` on zedBSD that makes
code for another CPU, needs `--sysroot` for a command that uses those files. A
command that stops before the link with `-nostdinc` or `-nostdlibinc` does not:
the headers it names come from the `-I` and `-isystem` directories, and the
standard directory, which also holds the headers of a freestanding
implementation, is not searched without a sysroot.

| File | Used for |
| --- | --- |
| `usr/include` | The directory of the standard headers. |
| `usr/lib/crt0.o` | The start file of a static program. |
| `usr/lib/crt1.o` | The start file of a dynamic program. |
| `usr/lib/libm.a`, `usr/lib/libc.a`, `usr/lib/libzedbsd-compiler-rt.a`, `usr/lib/libzedbsd-builtins.a` | The archives of a static link, in this order, read as one group. A sysroot that has no `libzedbsd-builtins.a` supplies `usr/lib/libclang_rt.builtins.a` in its place. |
| `usr/lib/libc.so` | The shared C library of a dynamic link. |
| `/lib/ld.so` | The run-time loader named by a dynamic program. The sysroot is not put in front of it, because the program uses that path when it runs. |

There is one start file for each kind of program, and no `crti`, `crtn` or
begin and end files: the C library's start code calls `main` and `exit`. `-l`
searches the `-L` directories and then `usr/lib` and `lib` of the sysroot for
`lib<name>.so` and then `lib<name>.a`; `-l:file` names the file exactly. The
names `c`, `m`, `pthread`, `rt` and `xnet` are satisfied by the C library that
every link already contains, but only when no directory has a file of that
name.

A compiler may need to call a function where the target has no instruction,
and the programs it produces need those functions at run time. The names of
the arithmetic helpers and of `memcpy` and `memset` are fixed per target, in
`lib/zc_target.c`; the generic atomic functions are named by the front end:

| Function | When the compiler calls it | Provided by |
| --- | --- | --- |
| `memcpy`, `memset` | Copies and fills of large aggregates. | The C library |
| `__atomic_load`, `__atomic_store`, `__atomic_compare_exchange` and the other generic atomic functions | An atomic object that no instruction of the target can access in one operation (the size or the CPU level does not allow it). | The C library |
| `__tls_get_addr` | A general-dynamic thread-local access. | The run-time loader |
| `__addtf3`, `__multf3`, `__fixtfdi` and the rest of the binary128 helpers | `long double` arithmetic, comparison and conversion on arm64 and riscv64. | `libzedbsd-compiler-rt.a` (static link) or `libc.so` (dynamic link) |
| `__divdi3`, `__muldi3`, `__addsf3`, `__fixdfsi` and their kin | 64-bit integer operations of the 32-bit targets, and floating point where the CPU has none (soft float). The C library has the ten functions of 64-bit multiplication, division, remainder and shift as well (`src/libc/int64.c`), and they give the same values, also for a division by zero. | `libzedbsd-compiler-rt.a` |
| `__divti3`, `__udivti3`, `__modti3`, `__umodti3`, `__floattidf`, `__fixdfti` and the other conversions of 128-bit integers | Division, remainder and floating conversions of `__int128` on the 64-bit targets. | `libzedbsd-builtins.a` |
| `__cpu_indicator_init`, `__cpu_model`, `__cpu_features2` | `__builtin_cpu_init`, `__builtin_cpu_supports` and `__builtin_cpu_is` as LLVM's clang compiles them on x86_64 and i386. A feature is reported only if the kernel saves the registers it uses; `__builtin_cpu_is` knows the vendors `intel` and `amd` and no model. The system's `cc` folds the two queries to 0 and calls nothing. | `libzedbsd-builtins.a` |

Otherwise x86_64 code calls no arithmetic helper: integer division of up to
64 bits and every floating-point operation, `long double` included, are
instructions.

The C library converts `long double` to and from text, and computes the
`<math.h>` functions whose results C17 fixes, on the encodings with integer
arithmetic: the formats and the one rounding are in `src/libc/fpformat.c`,
used by `float-parse.c`, `format.c` and `math/long-double*.c`. On x86_64 and
i386, `libzedbsd-compiler-rt.a`, built with a 64-bit `long double`, leaves
these `long double` functions out.

The driver defines the macros that the headers use to see the target (`__STDC__`,
`__ZEDBSD__`, `__ELF__`, `__LP64__` and the CPU's own name, the type-size and
limit macros, `__CHAR_UNSIGNED__` where `char` is unsigned), and
`__STDC_VERSION__` as above.

## Building the toolchain and self-hosting

The tools are built by the package Makefile like the other base programs:
each of the nine programs lists the source files it needs, and the six driver
programs each contain the whole compiler. Any C89 compiler can build them,
including the toolchain's own. The Makefile can take the target options of
the platform from the platform's configuration, so that a `cc` built for a
platform makes that platform's code unless told otherwise.

Self-hosting is checked in stages by `tests/selfhost.sh`, with the helper
scripts in `userland/base/cc/tests/`:

| Stage | What it is |
| --- | --- |
| S0h | The tools built on a development host with the host's C compiler, as cross tools whose target is zedBSD (`build-host-tools.sh`). |
| S1 | The tools built on the host by S0h for the target system (`build-stage.sh`). |
| S2 | The tools built on the target system by S1, from the source tree. |
| S3 | The tools built on the target system by S2. |
| S1z | The tools built on the target system by S0z, a `cc` that another compiler built: the program given with `--s0z`, or the target system's own `/usr/bin/cc` when none is given. |

The check passes when the objects and programs of S2 and S3 are the same
byte for byte, and the objects of S1 are the same as those of S2 and of S1z.
The programs of S1 and S1z are not compared, because they depend on the
libraries they were linked with. The self-host set is `cc`, `c89`, `cpp`,
`as` and `ld` (`selfhost-sources.txt`); the other four driver programs differ
from `cc` only in a `main` that selects different defaults.

The other checks in `userland/base/cc/tests/` are, in order of the layer
they test: unit tests of every part (`run-host.sh`, under the host's address
and undefined-behaviour sanitizers); encoder tests that compare each
instruction's bytes with a decoder written separately from the encoder;
conformance programs for each revision of C (`run-c90.sh`), run in the IR
interpreter or as programs of the target; differential runs of generated
programs through the interpreter and through the generated code
(`run-diff.sh`); a sweep that compiles every header of the C library
(`header-sweep.sh`); and a test of the `c17` utility against the POSIX
description (`xcu-c17.sh`).

## Deterministic output

The same inputs and options give the same output, byte for byte, on any
host. The objects and executables contain no time stamp, process number or
host path of their own. Symbols, sections and strings are ordered by the order of the input,
never by a pointer value or the iteration order of a hash table. Constants
are folded by software arithmetic in `lib/zc_float.c`, not by the host's
floating-point unit, so a cross compiler agrees with a native one on the
value of `long double` constants.

The macros `__DATE__` and `__TIME__` stand for the clock time when the source
is read, unless the environment variable `SOURCE_DATE_EPOCH` holds a number
of seconds since the Epoch; then they stand for that time in UTC, and the
same source gives the same object on every run. The names that appear in the
output (for the `__FILE__` macro and in assertion messages) are the names as
the operands spell them, which is why the self-host stages compile from the
source directory with relative paths.

## Limitations

These are the limits of the toolchain as it is; `cc(1)` gives the same facts
for the points that concern a user of the compiler.

- `-g` is accepted and `cc` keeps the symbol names, but it produces no
  debugging information.
- Inline assembly is compiled for x86_64, i386, arm64 and riscv64 only (`__asm__`
  and `asm`, basic and extended, with the constraint letters and clobbers of
  each target given in `cc(1)`); on another target it is an error. The
  compiler chooses the registers of the operands that name no register, in
  the order its allocator takes them, and the assembler does not know every
  instruction a template may use.
- `-O2` (`-O3`, `-Ofast`) adds `short-branch`, `push-saves`, `slot-share`,
  `const-arith`, `place`, `schedule` and `loop-test` to `-O1`, and `-Os`
  (`-Oz`) adds those except `loop-test` plus `size-inline` and
  `no-function-align`; `copy-target`, `wide-copy`, `drop-extend`, `address` and
  `fold-load` are not enabled by any `-O` level yet. `PP_OPENMP_ENABLED`
  (`CCD_OPENMP_ENABLED`) is `0`, so `-fopenmp` has no effect on the code and
  OpenMP directives are not translated when the compiler is built normally.
- There is no link-time optimization. `-flto` gives a warning and ordinary
  objects, which link as they are: a program that asks for it can be built,
  while a build system that tries the option (CMake reads the text of the
  warning, others add `-Werror` or test with it) is told that it is not there.
  `-fno-lto` is accepted silently.
- The words that begin with `-f` or `-W` and are not options of `cc` are
  accepted without being checked, so that a misspelled one is not reported.
- `-march=`, `-mcpu=` and `-mtune=` do not change the instructions emitted for
  the 64-bit targets: the code is generated for the base of each architecture
  (on riscv64 they can ask for code sections aligned to 4 bytes, see "Targets",
  and `-mtune=sukuna` or `-mcpu=sukuna` selects the issue schedule used by the
  `schedule` pass). `-m32`
  and `-msoft-float` are not supported for them. On riscv64 `-mabi=lp64`
  selects the soft-float ABI, under which a function that needs a
  floating-point value is an error, as under `-mgeneral-regs-only` (work on
  floating constants alone is not such a need: see the end of the
  optimization section). That includes a structure, union or `_Complex` value of at most 64 bytes with a
  `float` or `double` member passed, returned or taken by `va_arg`: the back
  end has the `lp64d` convention only, which would put the member in a
  floating-point register. The
  linker takes the output's floating-point ABI from its inputs, which must all
  have the same one.
- The linker reads only part of the linker script language: no `MEMORY`,
  `INCLUDE`, `SORT`, data statements, fill expressions or segments other than
  `PT_LOAD`, and a script lays out a static executable only. It has no
  `DT_GNU_HASH`. Options that ask for what the
  output always does are accepted and ignored.
- m68k has no dynamic link, and i386, ppc32 and ppc64 link statically unless
  `-pie` or `-shared` is given.
- On riscv64 a static link fails if any of its objects uses the
  general-dynamic thread-local model, which is what `-fPIC` selects; compile
  such code without `-fPIC`, or link it dynamically.
- The compiler translates C only. It has no vector types and no SIMD
  intrinsics, so it defines neither `__SSE__`, `__SSE2__` nor `__ARM_NEON`
  (on x86_64 it defines `__SSE_MATH__` and `__SSE2_MATH__`: its scalar
  floating point is SSE's). It has no `_Imaginary` types, no bounds-checking
  functions of Annex K, and makes no claim for Annex F.
- `cc` must be told the target and sysroot when it makes code for a CPU other
  than the one it runs on, and a `cc` built for a CPU that has no back end
  cannot make code without `--target`.

## Sources

The toolchain was written from standards and manufacturers' documents, and
from the zedBSD tree's own headers and libraries for the facts of the system.
No source code of any other compiler, assembler or linker was read, and none
was copied. Where the standards and the processor documents do not fix a
value, a few choices follow the existing conventions of the target's system
and the published manuals of other toolchains: the format of `long double`
on the targets other than the three 64-bit ones (the same as `double`, to
agree with the C library the tree builds for them), the default alignment
of some types on m68k, the names of some predefined macros of i386 and
m68k, and the way ppc64 adds the addend of one relocation. The comment above
each such table says which. The general shape of the intermediate
representation is the one place where a published description of another
compiler's design was read (see the last item below).

- Language: the ISO C standards, read in the freely published texts that
  stand for them: the late public draft of ANSI X3.159-1989, which ISO/IEC
  9899:1990 adopts (its section numbers are read across to the 1990 ones);
  the committee draft N1256, which is ISO/IEC 9899:1999 with Technical
  Corrigenda 1 to 3; N2310, the first working draft after C17, for C17; and
  the C23 working drafts N3096 and N3220. There is no text of C11 among them:
  C11 is read by the rules of C17. POSIX.1-2024 (IEEE Std 1003.1-2024) for
  the `c17` utility and the headers' feature selection, and POSIX.1-2008 for
  `c99`.
- Object files and linking: the System V Application Binary Interface,
  generic part (Edition 4.1 and the later working text of the object file
  and program loading chapters), and Ulrich Drepper, *ELF Handling For
  Thread-Local Storage* (version 0.21).
- Processor ABIs: the System V psABI for AMD64 (version 1.0); the Arm
  *Procedure Call Standard for the Arm 64-bit Architecture* and *ELF for the
  Arm 64-bit Architecture* (2026Q3 release); the RISC-V ELF psABI (version
  1.0); the System V psABI for Intel386 (version 1.0 and the fourth edition)
  and for PowerPC (1995), and the 64-bit ELF V2 ABI for Power (revision 1.5);
  for m68k, the System V practice recorded in the M68000 Family Programmer's
  Reference Manual and the processor's user's manuals.
- Instruction sets: the Intel 64 and IA-32 Architectures Software Developer's
  Manual (combined volumes); the Arm *A64 Instruction Set for A-profile
  architecture* (DDI 0596) and the A64 ISA XML release that goes with it;
  *The RISC-V Instruction Set Manual, Volume I: Unprivileged ISA* (20240411);
  the PowerPC Programming Environments Manuals for 32-bit and 64-bit
  implementations; the M68000 Family Programmer's Reference Manual and the
  M68040 User's Manual.
- Floating point: IEEE 754.
- Algorithms: M. Poletto and V. Sarkar, "Linear Scan Register Allocation"
  (1999), for the register allocator; A. V. Aho, R. Sethi and J. D. Ullman,
  *Compilers: Principles, Techniques, and Tools* (1986), for data-flow
  analysis and the cleanups of the optimizer.
- The OpenMP API specification (versions 2.5 and 5.2), for the OpenMP code
  that the driver does not enable.
- The intermediate representation owes its general shape to the basic block
  and terminator model of the LLVM Language Reference Manual (the idea only:
  the IR here is not in SSA form and has a text form of its own), and to the
  typed, sign-less integer values of WebAssembly (WebAssembly Core
  Specification, version 2.0); it is not compatible with either.

Where a table in the source uses a number from one of these documents (an
opcode, a relocation type, a size), the comment above it names the document
and the section.
