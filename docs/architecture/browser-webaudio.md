# The browser's Web Audio

Status: Web Audio is **hidden by default**. Scripts see its interfaces only
when the browser runs with `BROWSER_WEBAUDIO=1`.

This document is for anyone about to change the Web Audio of the browser
engine. It says which file does what, which thread computes, how the sound
reaches the mixer, and which rules a change must keep. All paths are relative
to `userland/desktop/libbrowser/`.

## The parts

| Part | Files |
| --- | --- |
| The interfaces scripts see | `bind/surface-js/web-audio.js` (made when a page first uses one), over the natives of `bind/web-audio.c` |
| The graph: nodes, connections, one quantum | `webaudio/graph.c`, `bus.c`, `channel.c`, `node.h` |
| Parameters and their schedules | `webaudio/param.c` |
| Sources | `webaudio/source.c`, `oscillator.c` |
| Effects | `webaudio/biquad.c`, `delay.c`, `shaper.c`, `analyser.c`, `convolver.c` (over `convolve.c`, `fourier.c`), `compressor.c`, `panner.c`, `iir.c` |
| Sound from and to elsewhere | `webaudio/tap.c` (a media element's sound), `script.c` (`ScriptProcessorNode`) |
| A graph shared by threads, and its news | `webaudio/context.c` |
| Computing in real time | `webaudio/live.c` |
| Computing an `OfflineAudioContext` | `webaudio/offline.c` |
| `decodeAudioData` | `webaudio/decode.c`, over `mediafile` and `libmedia` |

Nothing under `webaudio/` knows of scripts, and nothing of the garbage
collector's heap is touched by a thread that computes.

## The graph and its lock

A graph has one lock. A script's change (a connection, a scheduled value, a
start) takes it for that change; the computing thread takes it for one quantum
of 128 frames. So a script waits for one quantum at the longest, and the sound
already written covers the wait of the thread.

A node lives while something holds it: its JavaScript object, a connection
into it, or a source that plays. An object's finalizer only lets its hold go.
Nodes that ring on after their input ended (delays, filters, the convolver,
the compressor) mark themselves as sounding until everything they hold is
below `WEBAUDIO_AUDIBLE`. The objects of sources are kept by their context
until `ended` was delivered.

A quantum known to be silent is marked so, and a node whose input is silent
and that does not ring is not computed. A parameter without a schedule and
without an input is one value for the quantum.

## Real time

One thread of the process, `browser-webaudio`, computes every `AudioContext`
that plays:

```text
  script thread --(the graph's lock)--> graph
                                          ^ one quantum at a time
  browser-webaudio ----------------------- --> a source of the mixer (base/audio.c) --> device
```

- A context is one source of the engine's mixer, as a `<video>` is. What
  differs between systems lies below the mixer. A context at another rate than
  48000 Hz is converted by `webaudio/resample.c` before it is written.
- 20 ms are kept written ahead of what the mixer took, 40 and then 80 ms after
  the source once ran empty. The mixer keeps another 60 ms ahead of the device.
- When nothing sounded for a second, the context **rests**: its source is held
  and the clock moves `currentTime` on. The thread looks at a resting context
  every 50 ms.
- `currentTime` is the time computed, not the time heard, and stays the same
  within one task. `getOutputTimestamp` and `outputLatency` tell of the heard.

A context that begins to sound is computed 80 ms ahead at once. So **the
thread is told of a start only after the task that made it** (`computeLater`
in `web-audio.js`): a script reads `currentTime` once and schedules from it,
and if the thread went ahead during that task, a short sound would lie in the
past before it was scheduled whole.

A page kept for Back and Forward makes no sound: as it is put away its
contexts are held (`bind_web_audio_put_away`), and as it is shown again those
that ran go on from where they stood. Scripts see no change of state, only a
`currentTime` that did not move. A page with a media element is not kept, so
its sound ends with it.

A context runs when it is not closed, the page wants it to, and the person has
touched the page. The last is looked at in the constructor, in `resume()` and
in a source's `start()`. `BROWSER_AUTOPLAY=1` counts as a touch, for tests.

## Offline

`startRendering` computes on a thread of its own, as fast as it can, two
contexts at a time in the process. The thread is given back while the
rendering stands at a `suspend` or waits for a `ScriptProcessorNode`'s answer,
so the result does not depend on how fast the page is. At the end the state
becomes `closed`, the promise is resolved, and after its reactions
`statechange` and `complete` are fired.

## News

A computing thread never calls a script. It sets a bit in the context (a
source ended, a stop, a block for a script processor, the end) and wakes the
page. The page's thread takes the bits in its turn and delivers them in one
task: the state first, then the promises, then the events.

A page that goes takes its contexts off the list, stops the wakes and marks
them as closing; it waits for no thread.

## Buffers and decoding

An `AudioBuffer`'s samples are counted memory outside the heap.
`getChannelData` gives a `Float32Array` over the same memory, and the
computing reads it too: nothing is copied, and a change while the buffer plays
is heard.

`decodeAudioData` takes the bytes of its `ArrayBuffer`, decodes on a thread of
the engine and gives a buffer at the context's rate. `libmedia` gives 16-bit
stereo, so a file with more channels is mixed down and samples have 16 bits. A
result larger than 512 MiB is refused.

## AudioWorklet

Shown only with `BROWSER_AUDIOWORKLET=1` as well. A context's `audioWorklet`
scope is a worker of its own (`bind/audio-worklet.c`,
`bind/prelude/audio-worklet.js`); the node, its parameters and its port are in
`web-audio.js`. The page and the scope talk over a hidden pair of ports: the
processors registered and the failures come back on it, and `addModule`'s
answer. `AudioWorkletNode` asks for its processor on it, and an offline
computing waits until the processor is there or failed. `process()` is not
called yet, so a worklet node is silent.

A limit: the hidden pair and `audioWorklet.port` deliver their messages in
their own tasks. A processor registered after a module posted on `port` may be
seen by the page only after that message, and a later one, were handled.
`addModule`'s answer always comes after the names registered before it.

## What is not there

The nodes of `MediaStream`, `setSinkId`, `renderSizeHint` and `playbackStats`
are not implemented. A panner's `HRTF` keeps its name and sounds as
`equalpower`.

## Tests

`tests/browser-webaudio-*-host-test.sh` compare each part with its equation,
linked alone with the sanitizers, without a device or a thread of time.
`tests/browser-webaudio-host-test.sh` renders pages
(`tests/browser-webaudio/*.html`) in the browser.
