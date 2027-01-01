# The browser's WebAssembly

Status: WebAssembly is **on by default**. To turn it off, run the browser with
`BROWSER_WASM=0`: scripts then see no `WebAssembly` object. No other value turns
it off, and the variable is read once in the life of the program. Code runs in the
interpreter. With `BROWSER_JIT_WASM=1` the baseline compiler makes machine code
of it (browser-jit.md); it is off by default.

This document is for anyone about to change the WebAssembly support of the
browser engine. It says what the engine runs, how a module goes from bytes to
a call, which file does what, what scripts see, and which rules a change must
keep. All paths are relative to `userland/desktop/libbrowser/`.

## What it runs

WebAssembly 2.0 without SIMD: the integer and floating-point instructions,
multiple results, sign extension, saturating truncation, bulk memory and
reference types (`funcref` and `externref`, several tables). Of 3.0 it runs
exception handling, both forms, and tail calls (`return_call` and
`return_call_indirect`). A module may have at most one memory. An operation on
floating-point values that gives a NaN (arithmetic, roundings, `min`, `max`,
`promote`, `demote`) gives the canonical one with the sign clear, while `abs`,
`neg`, `copysign`, reinterpretations, loads and stores keep a NaN's bits.

There are no threads and shared memories, no SIMD, no 64-bit memories, no typed
function references (`return_call_ref` with them) and no types of the
garbage-collection proposal.
A module that uses any of them is refused when it is read or checked, with a
`CompileError`.

## From bytes to a call

```text
  bytes -> wasm/module.c, wasm/reader.c   sections into arrays
        -> wasm/validate.c                every function, at compile time
        -> wasm/compile.c                 one function, at its first call
        -> vm/raw.c                       the loop that runs it
```

`module.c` takes a copy of the bytes and reads the sections; names, bodies and
constant expressions stay in the copy. `validate.c` checks every function,
constant expression and segment before anything runs, so later steps need not
check types again. `compile.c` turns one validated function into a code unit of
raw numbers the first time it is called. `vm/raw.c` runs those units on the same
frames as JavaScript's. Reading and checking know nothing of the heap, a realm
or JavaScript.

`compile`, `instantiate` of bytes and the streaming forms read and check a
module of 16 KiB or more on a parse thread (`base/job.h`), from a copy of the
bytes taken while the script calls; `wasm/compile-job.c` is the job, and touches
no heap and no realm. Its end only wakes the page's thread, which settles the
promises in the order the jobs ended, each with its microtasks, from the loops
that move the page (`bind/wasm-compile.c`). A realm or a page that goes drops
its compilings without waiting for them. `new Module`, `validate`, smaller
modules and a program without threads compile on the page's thread. At most
256 MiB of copies (64 MiB with 32-bit addresses) wait at once; past that the
promise is refused with a `RangeError`.

| File | Role |
| --- | --- |
| `wasm/reader.c`, `wasm/module.c` | the module format |
| `wasm/instruction.c`, `wasm/opcodes.inc` | one instruction at a time, shared by checking and translating |
| `wasm/validate.c` | the validation of functions, expressions and segments |
| `wasm/compile.c`, `wasm/compile-ops.inc` | a function into a code unit |
| `vm/raw.c`, `vm/raw.h`, `vm/raw-ops.inc`, `vm/raw-float.h` | code units, frames, the loop and the float operations |
| `wasm/instance.c`, `wasm/host.c`, `wasm/errors.c` | instances, what the loop asks of them, errors |
| `wasm/memory.c`, `wasm/table.c`, `wasm/types.c` | memories, tables, globals and the numbers of function types |
| `wasm/compile-job.c`, `bind/wasm-compile.c` | a module read and checked on a parse thread, and the promises that wait for it |

## Registers and references

The registers of a frame are of two kinds that the code unit fixes: the first
ones hold raw numbers, which the garbage collector does not look at, and the
others hold references (values, `null` among them), which it does. A reference
is never kept in a number register, and a number is never read as a reference.
A call's arguments and results are passed as a run of number registers and a run
of reference registers. A code unit is checked against its instance when it is
made, so the loop does not check a register, function, table or segment number
again.

## Exceptions

A tag (`wasm/api-tag.c`, `wasm/module.c`) is a type with identity: two tags of
the same parameters are two tags, and `WebAssembly.JSTag` is the one that
catches what a script threw. `throw` makes a `WebAssembly.Exception` that
carries the tag's numbers and references; a `catch` or a `try_table` clause
takes it apart again. What a handler holds, an `exnref` among it, is a
reference: any value a script threw, or that object. A null `exnref` is no
exception (`throw_ref` of it traps), so a caught `null` of a script is kept as
a mark of its own and thrown again as `null`.

Both forms are run: `try`/`catch`/`rethrow`/`delegate`, and `try_table` with
`throw_ref`. A function that mixes them is refused. Both become handlers of the
code unit (ranges of instructions, the innermost first) and ordinary branches
that test the tag, so a `try` that is entered costs nothing. A throw leaves the
frames of WebAssembly and of JavaScript by the same walk.

Some errors no handler of WebAssembly catches, though a script does: traps and
the `RangeError` of a stack that ran out, also when a script throws them again.
A request to end a task (a closed page, a terminated Worker) reaches no handler
at all.

## Tail calls

`return_call` and `return_call_indirect` put the callee's frame in the place of
the running one (`vm/raw.c`), so calls of this kind do not grow the stack. The
callee's results must be the caller's. The handlers of the replaced function are
gone, and an exception of the callee goes to the caller's caller. A call that
finds no room for the callee's frame throws from the running frame, whole.

## Memory

A memory reserves the address space of every page it may ever have and commits
only the pages in use, so growing never moves a byte. Every load and store
compares its address with the current size; there are no guard pages.

`Memory.buffer` is an `ArrayBuffer` lent over the memory's bytes. Scripts cannot
transfer it. `grow` detaches it, even when it grows by nothing, and the next read
of `buffer` makes another. A native function that took the address before the
detach can only reach bytes the memory still has.

## The JavaScript API

| File | What it has |
| --- | --- |
| `wasm/api.c` | the object, its errors, the question to the policy |
| `wasm/api-module.c` | `Module`, `validate`, the reading of a script's bytes |
| `wasm/api-instance.c` | `Instance`, its imports and exports |
| `wasm/api-table.c`, `wasm/api-memory.c`, `wasm/api-global.c` | `Table`, `Memory`, `Global` |
| `wasm/api-async.c` | `compile`, `instantiate` and their streaming forms |
| `wasm/api-function.c` | values and the functions that cross between the two sides |

The `WebAssembly` object is made at the first read of its name, in a window, a
worker and the script tool. It has `CompileError`, `LinkError` and
`RuntimeError`, and a message begins with the name of the function that was
called (`WebAssembly.compile(): ...`). `new Module`, `compile` and `instantiate`
read and copy the bytes while the script calls, so a later change of the
script's buffer changes nothing.

A `Module` goes in a structured clone (`structuredClone`, `postMessage` to a
Worker, a port or a frame): the receiver's `Module` is of its own realm and
shares the compiled module, and one read in another origin is not given. The
session history (`pushState`, `replaceState` and the Navigation API) refuses
it, and the other objects of WebAssembly cannot be copied, each with a
`DataCloneError`.

## Streaming

`compileStreaming` and `instantiateStreaming` take a `Response` or a promise of
one. Reading the `Response` is JavaScript of the network prelude
(`bind/prelude/net.js`); compiling is C (`wasm/api-async.c`). They are joined by
one function that the prelude keeps in the realm (`setWasmSource`): it calls
back once, with the bytes or with why they did not come. A realm without that
function, as in the script tool, does not have the two names.

The module is compiled **after the whole body has arrived**. What is looked at,
in order, where the first that applies ends it:

1. `instantiateStreaming` only: the second argument, when given, is an object
   (`TypeError` otherwise).
2. The Content Security Policy (`CompileError`).
3. The source, awaited as `Promise.resolve` would; a rejection passes through.
4. The source is a `Response` of this engine, made by its constructor, whatever
   a page has put over its members.
5. The status is 200 to 299.
6. The `Content-Type` is `application/wasm`, less tabs and spaces at its ends,
   in any case of letters, without parameters.
7. The body has not been read or locked.
8. Then the body is read, and a failure of that reading rejects with the reason
   `arrayBuffer()` would give.

Every failure rejects the promise; neither function throws. The imports are read
after the module is compiled, and their errors are told as
`WebAssembly.instantiate()`'s.

## Content Security Policy

Compiling a module from bytes needs `'wasm-unsafe-eval'` or `'unsafe-eval'` when
a policy has a `script-src` (or a `default-src` standing for it).

| Policy's `script-src` has | WebAssembly from bytes | `eval` |
| --- | --- | --- |
| no policy, or no `script-src` and `default-src` | allowed | allowed |
| neither keyword | refused | refused |
| `'wasm-unsafe-eval'` | allowed | refused |
| `'unsafe-eval'` | allowed | allowed |

Every policy of the document must allow it. A report-only policy sends its
event and refuses nothing. The violation has `blockedURI` `wasm-eval`, the
directive `script-src`, and no sample.

`new Module`, `compile`, `instantiate` of bytes, `compileStreaming` and
`instantiateStreaming` ask the policy. `instantiate` of a `Module`,
`new Instance`, `validate`, and `Memory`, `Table` and `Global` do not. One call
asks once, so a policy sends at most one event for it: the streaming forms ask
when they are called and not again when the body has arrived.

## Limits

- A module from a script is at most 64 MiB (`RangeError` otherwise). The reading
  and checking of `new Module` and `validate` stop the page for as long as they
  take.
- A memory holds at most 32768 pages (2 GiB). A machine with 32-bit addresses
  reserves 4096 pages unless the memory starts larger, and cannot grow past what
  it reserved.
- A table's smallest size is at most 10,000,000 items, and a module has at most
  100 tables (`wasm/module.h` has the other counts).

## Where this browser differs from Chromium

- A `Module` posted to a `data:` URL Worker, whose origin is opaque, is not
  given (the Worker hears `messageerror`); Chromium gives it. A window of
  another origin hears nothing where Chromium fires `messageerror`, and a
  `BroadcastChannel` gives the `Module` where Chromium gives `null`.

- When the reading of a streamed body fails (an abort, a network error, a stream
  that errors), the promise rejects with the reason `arrayBuffer()` would give.
  Chromium gives its own `TypeError`.
- `new Response('')` as a source is refused as an empty module with another
  message than Chromium's. The kind of the error is the same.

## Checking a change

The host tests in `tests/`:

- `browser-wasm-module-host-test.sh`, `browser-wasm-validate-host-test.sh`,
  `browser-wasm-compile-host-test.sh`, `browser-wasm-raw-host-test.sh`,
  `browser-wasm-raw-float-host-test.sh`, `browser-wasm-store-host-test.sh` and
  `browser-wasm-instance-host-test.sh`: each layer alone.
- `browser-wasm-compile-job-host-test.sh`: the compiling on a parse thread,
  under ASan and TSan.
- `browser-wasm-spec-host-test.sh`: the specification's tests (needs
  `WASM_SPEC`).
- `browser-wasm-api-host-test.sh`: the JavaScript API (`WPT_JSAPI` adds the
  web platform tests' pages).
- `browser-wasm-web-host-test.sh`: the policy and the streaming forms in a
  window and a worker.
