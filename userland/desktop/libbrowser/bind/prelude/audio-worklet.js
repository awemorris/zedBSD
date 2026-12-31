// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The global of an audio worklet
  // A worklet's window is a worker's (worker.js) whose global has the JavaScript names and a few of its own.  The page and
  // the scope talk over the worker's hidden pair of ports: toward the scope [5] with a port (the one the two sides share)
  // and [1, id, url, credentials] for addModule, and toward the page [11, id, kind, error] (kind 0: it ran, 1: it could not
  // be fetched, 2: it is rejected with error) and [13, message, filename, lineno, colno] for an uncaught error.
  var WORKLET_THEN = UNCURRY(Promise.prototype.then);
  // The names an audio worklet's global keeps.
  var WORKLET_NAMES =
    'AggregateError Array ArrayBuffer AsyncDisposableStack Atomics BigInt BigInt64Array BigUint64Array Boolean DataView Date ' +
    'DisposableStack Error EvalError FinalizationRegistry Float16Array Float32Array Float64Array Function Infinity Int16Array ' +
    'Int32Array Int8Array Intl Iterator JSON Map Math NaN Number Object Promise Proxy RangeError ReferenceError Reflect RegExp ' +
    'Set String SuppressedError Symbol SyntaxError Temporal TypeError URIError Uint16Array Uint32Array Uint8Array ' +
    'Uint8ClampedArray WeakMap WeakRef WeakSet WebAssembly decodeURI decodeURIComponent encodeURI encodeURIComponent escape ' +
    'eval globalThis isFinite isNaN parseFloat parseInt undefined unescape MessagePort console WorkletGlobalScope ' +
    'AudioWorkletGlobalScope';
  // The port shared with the page, once it came.
  var workletShared = null;
  // Answers one addModule of the page's; an error that cannot be sent is told as one that could not be fetched.
  function workletReply(id, kind, error) {
    try {
      native.portPost(workerScopeId, [11, id, kind, error], undefined, null, 'AudioWorkletGlobalScope');
    } catch (e) {
      if (kind === 2) workletReply(id, 1, null);
    }
  }
  // Loads and runs one module the page asked for.
  function workletAdd(id, url, credentials) {
    var added;
    try {
      added = native.workletImport(url, credentials);
    } catch (e) {
      workletReply(id, 2, e);
      return;
    }
    WORKLET_THEN(added, function (kind) { workletReply(id, kind, null); }, function (error) { workletReply(id, 2, error); });
  }
  // A read-only attribute of the worklet's global.
  function workletAttribute(name, get) {
    OBJECT_DEFINE_PROPERTY(g, name, { __proto__: null, get: get, set: undefined, enumerable: true, configurable: true });
  }
  // Makes the window an audio worklet's global, whose end of the worker's pair is id.
  function makeWorkletScope(id) {
    // The modules may be named by the page's object URLs, and name their own.
    shareObjectUrls();
    workerScopeId = id;
    workerErrorTag = 13;
    workerScopePort = portAdopt(id);
    stateOf(workerScopePort).sink = {
      message: function (data, ports) {
        if (data === null || typeof data !== 'object') return;
        if (data[0] === 5) workletShared = ports[0];
        else if (data[0] === 1) workletAdd(data[1], data[2], data[3]);
      },
      failed: function () {},
      note: function () {}
    };
    class WorkletGlobalScope {
      constructor() { throw illegalConstructor('WorkletGlobalScope', new.target); }
    }
    class AudioWorkletGlobalScope extends WorkletGlobalScope {
      constructor() { throw illegalConstructor('AudioWorkletGlobalScope', new.target); }
    }
    var rate = native.workletRate();
    workerNarrowNames(WORKLET_NAMES);
    WORKER_SET_PROTOTYPE_OF(g, AudioWorkletGlobalScope.prototype);
    tag(WorkletGlobalScope, 'WorkletGlobalScope');
    tag(AudioWorkletGlobalScope, 'AudioWorkletGlobalScope');
    def(g, 'WorkletGlobalScope', WorkletGlobalScope);
    def(g, 'AudioWorkletGlobalScope', AudioWorkletGlobalScope);
    workletAttribute('sampleRate', function () { return rate; });
    workletAttribute('currentFrame', function () { return native.workletFrame(); });
    workletAttribute('currentTime', function () { return native.workletFrame() / rate; });
    workletAttribute('renderQuantumSize', function () { return 128; });
    workletAttribute('port', function () { return workletShared; });
    publishMembers();
  }
