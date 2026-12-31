// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- The global of an audio worklet
  // A worklet's window is a worker's (worker.js) whose global has the JavaScript names and a few of its own.  The page and
  // the scope talk over the worker's hidden pair of ports.  Toward the scope: [5] with a port (the one the two sides
  // share); [1, id, url, credentials, record] for addModule (record: the [bytes, type] of the Blob a blob: URL names, or
  // null); [3, tag], the next message is the construction of the node of a number; and [2, tag, name, options] with the
  // processor's port.  Toward the page: [10, name, [[name, default, min, max, rate], ...]] for a registered processor;
  // [11, id, kind, error] (kind 0: it ran, 1: it could not be fetched, 2: it is rejected with error);
  // [[12, tag], message, filename, lineno, colno] for a processor that failed; and [13, message, filename, lineno, colno]
  // for an uncaught error.
  var WORKLET_THEN = UNCURRY(Promise.prototype.then);
  // The names an audio worklet's global keeps.
  var WORKLET_NAMES =
    'AggregateError Array ArrayBuffer AsyncDisposableStack Atomics BigInt BigInt64Array BigUint64Array Boolean DataView Date ' +
    'DisposableStack Error EvalError FinalizationRegistry Float16Array Float32Array Float64Array Function Infinity Int16Array ' +
    'Int32Array Int8Array Intl Iterator JSON Map Math NaN Number Object Promise Proxy RangeError ReferenceError Reflect RegExp ' +
    'Set String SuppressedError Symbol SyntaxError Temporal TypeError URIError Uint16Array Uint32Array Uint8Array ' +
    'Uint8ClampedArray WeakMap WeakRef WeakSet WebAssembly decodeURI decodeURIComponent encodeURI encodeURIComponent escape ' +
    'eval globalThis isFinite isNaN parseFloat parseInt undefined unescape MessagePort console DOMException ' +
    'WorkletGlobalScope AudioWorkletGlobalScope';
  // The built-ins registerProcessor needs, taken before a module can change them; the most a float may be.
  var WORKLET_ITERATOR = Symbol.iterator, WORKLET_FROUND = Math.fround, WORKLET_MOST = 3.4028234663852886e38;
  // The classes registered, by name, each { ctor, descriptors }; the processors made, by their node's number, each
  // { processor, port }; the construction under way, { port, used }, or null; and the number of the node whose
  // construction is the next message (0: none).
  var workletProcessors = OBJECT_CREATE(null), workletNodes = OBJECT_CREATE(null);
  var workletConstructing = null, workletExpected = 0;
  // Whether an object is an AudioWorkletProcessor (set by the class).
  var workletIsProcessor;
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
  // Adds to a list of this file's own, whatever a module put on Array.prototype.
  function workletAppend(list, value) {
    OBJECT_DEFINE_PROPERTY_AS_IS(list, list.length, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
  }
  // Loads and runs one module the page asked for.  A blob: URL whose Blob the page read at the call is kept in this
  // global's own table, so that one revoked since still loads.
  function workletAdd(id, url, credentials, record) {
    var added;
    if (record !== null && record !== undefined) objectUrlBlobs[objectUrlName(url)] = record;
    try {
      added = native.workletImport(url, credentials);
    } catch (e) {
      workletReply(id, 2, e);
      return;
    }
    WORKLET_THEN(added, function (kind) { workletReply(id, kind, null); }, function (error) { workletReply(id, 2, error); });
  }
  // Tells the page that the processor of the node of a number failed, with a message of its own.
  function workletFailed(tag, message) {
    try {
      native.portPost(workerScopeId, [[12, tag], message, '', 0, 0], undefined, null, 'AudioWorkletGlobalScope');
    } catch (e) { /* the pair is gone */ }
  }
  // Tells the page that it failed with a thrown value: the error hook sends it with the place it was thrown from, tagged
  // with the node's number.
  function workletReport(tag, exception) {
    var plain = workerErrorTag;
    workerErrorTag = [12, tag];
    native.workletReport(exception);
    workerErrorTag = plain;
  }
  // Makes the processor of the node of a number from the class of a name, with the options and the end of the port the
  // page sent.  The page's computing waits until the answer, so it is given however the construction ends.
  function workletConstruct(tag, name, options, port) {
    var registered = workletProcessors[name], processor;
    workletConstructing = { __proto__: null, port: port, used: false };
    try {
      processor = REFLECT_CONSTRUCT(registered.ctor, [options]);
      if (workletIsProcessor(processor)) {
        workletNodes[tag] = { __proto__: null, processor: processor, port: port };
      } else {
        workletFailed(tag, "TypeError: The constructor of '" + name + "' did not give an AudioWorkletProcessor.");
        shut(port);
      }
    } catch (e) {
      workletReport(tag, e);
      shut(port);
    } finally {
      workletConstructing = null;
      native.workletMade(tag);
    }
  }
  // A float of a descriptor: a finite number, rounded to single precision, or a TypeError.
  function workletFloat(value, told) {
    var number = WORKLET_FROUND(+value);
    if (number - number !== 0) throw new SAFE_TYPE_ERROR(told + 'The provided float value is non-finite.');
    return number;
  }
  // One item of parameterDescriptors as an AudioParamDescriptor, read in the order of its members' names.
  function workletDescriptor(value, told) {
    var made = { __proto__: null, name: '', initial: 0, least: -WORKLET_MOST, most: WORKLET_MOST, rate: 'a-rate' }, member, text;
    if (value !== undefined && value !== null && typeof value !== 'object' && typeof value !== 'function')
      throw new SAFE_TYPE_ERROR(told + "The provided value is not of type 'AudioParamDescriptor'.");
    if (value === undefined || value === null) value = null;
    if (value !== null) {
      member = value.automationRate;
      if (member !== undefined) {
        text = `${member}`;
        if (text !== 'a-rate' && text !== 'k-rate')
          throw new SAFE_TYPE_ERROR(told + "The provided value '" + text + "' is not a valid enum value of type AutomationRate.");
        made.rate = text;
      }
      member = value.defaultValue;
      if (member !== undefined) made.initial = workletFloat(member, told);
      member = value.maxValue;
      if (member !== undefined) made.most = workletFloat(member, told);
      member = value.minValue;
      if (member !== undefined) made.least = workletFloat(member, told);
      member = value.name;
    } else {
      member = undefined;
    }
    if (member === undefined) throw new SAFE_TYPE_ERROR(told + "Failed to read the 'name' property from 'AudioParamDescriptor': Required member is undefined.");
    made.name = `${member}`;
    return made;
  }
  // parameterDescriptors, walked once with its own iterator, as a list of descriptors in their order.
  function workletDescriptors(given, told) {
    var list = [], items = [], method, iterator, next, step, i;
    if (given === undefined) return list;
    if (given === null || (typeof given !== 'object' && typeof given !== 'function'))
      throw new SAFE_TYPE_ERROR(told + 'The parameterDescriptors is not iterable.');
    method = given[WORKLET_ITERATOR];
    if (typeof method !== 'function') throw new SAFE_TYPE_ERROR(told + 'The parameterDescriptors is not iterable.');
    iterator = REFLECT_APPLY(method, given, []);
    if (iterator === null || (typeof iterator !== 'object' && typeof iterator !== 'function'))
      throw new SAFE_TYPE_ERROR(told + 'The parameterDescriptors is not iterable.');
    next = iterator.next;
    for (;;) {
      step = REFLECT_APPLY(next, iterator, []);
      if (step === null || (typeof step !== 'object' && typeof step !== 'function'))
        throw new SAFE_TYPE_ERROR(told + 'The iterator did not give an object.');
      if (step.done) break;
      workletAppend(items, step.value);
    }
    for (i = 0; i < items.length; i++) workletAppend(list, workletDescriptor(items[i], told));
    return list;
  }
  // registerProcessor(name, ctor): the checks, then the class is kept and the page is told of its parameters.
  function workletRegister(name, ctor, given) {
    var told = "Failed to execute 'registerProcessor' on 'AudioWorkletGlobalScope': ";
    var prototype, descriptors, rows = [], names = OBJECT_CREATE(null), one, i;
    if (given < 2) throw new SAFE_TYPE_ERROR(told + '2 arguments required, but only ' + given + ' present.');
    name = `${name}`;
    if (name === '') throw new SAFE_DOM_EXCEPTION(told + 'The name provided cannot be empty.', 'NotSupportedError');
    if (workletProcessors[name] !== undefined)
      throw new SAFE_DOM_EXCEPTION(told + "A processor with the name '" + name + "' is already registered.", 'NotSupportedError');
    if (!native.isConstructor(ctor)) throw new SAFE_TYPE_ERROR(told + 'The class definition of AudioWorkletProcessor should be a constructor.');
    prototype = ctor.prototype;
    if (prototype === null || (typeof prototype !== 'object' && typeof prototype !== 'function'))
      throw new SAFE_TYPE_ERROR(told + 'The class definition of AudioWorkletProcessor has no prototype object.');
    descriptors = workletDescriptors(ctor.parameterDescriptors, told);
    for (i = 0; i < descriptors.length; i++) {
      one = descriptors[i];
      if (names[one.name] === true)
        throw new SAFE_DOM_EXCEPTION(told + "Found a duplicate name '" + one.name + "' in parameterDescriptors.", 'NotSupportedError');
      names[one.name] = true;
      if (one.initial < one.least || one.initial > one.most)
        throw new SAFE_DOM_EXCEPTION(told + "The default value of '" + one.name + "' is outside its range.", 'InvalidStateError');
      workletAppend(rows, [one.name, one.initial, one.least, one.most, one.rate]);
    }
    workletProcessors[name] = { __proto__: null, ctor: ctor, descriptors: rows };
    native.portPost(workerScopeId, [10, name, rows], undefined, null, 'AudioWorkletGlobalScope');
  }
  // A read-only attribute of the worklet's global.
  function workletAttribute(name, get) {
    OBJECT_DEFINE_PROPERTY(g, name, { __proto__: null, get: get, set: undefined, enumerable: true, configurable: true });
  }
  // Makes the window an audio worklet's global, whose end of the worker's pair is id.
  function makeWorkletScope(id) {
    // What a message brings that the scope does not expose (Blob, File, FileList and ImageData) does not read here: the
    // message fails to deserialize.
    var unexposed = function () { throw new SAFE_DOM_EXCEPTION('This value cannot be deserialized in an AudioWorkletGlobalScope.', 'DataCloneError'); };
    native.shared.clone.makeBlob = unexposed;
    native.shared.clone.makeFile = unexposed;
    native.shared.clone.makeFileList = unexposed;
    native.shared.clone.makeImageData = unexposed;
    // The modules may be named by the page's object URLs, and name their own.
    shareObjectUrls();
    workerScopeId = id;
    workerErrorTag = 13;
    workerScopePort = portAdopt(id);
    stateOf(workerScopePort).sink = {
      message: function (data, ports) {
        if (data === null || typeof data !== 'object') return;
        if (data[0] === 5) workletShared = ports[0];
        else if (data[0] === 1) workletAdd(data[1], data[2], data[3], data[4]);
        else if (data[0] === 3) workletExpected = data[1];
        else if (data[0] === 2) {
          workletExpected = 0;
          workletConstruct(data[1], data[2], data[3], ports[0]);
        }
      },
      // A construction whose options this global cannot read fails: the message before it named the node.
      failed: function () {
        var expected = workletExpected;
        workletExpected = 0;
        if (expected === 0) return;
        workletFailed(expected, "DataCloneError: The options of the AudioWorkletNode could not be read by the worklet.");
        native.workletMade(expected);
      },
      note: function () {}
    };
    class WorkletGlobalScope {
      constructor() { throw illegalConstructor('WorkletGlobalScope', new.target); }
    }
    class AudioWorkletGlobalScope extends WorkletGlobalScope {
      constructor() { throw illegalConstructor('AudioWorkletGlobalScope', new.target); }
    }
    class AudioWorkletProcessor {
      #port;
      static {
        workletIsProcessor = function (object) { return object !== null && typeof object === 'object' && #port in object; };
      }
      constructor() {
        var current = workletConstructing;
        if (current === null || current.used)
          throw new SAFE_TYPE_ERROR("Failed to construct 'AudioWorkletProcessor': Illegal constructor");
        current.used = true;
        this.#port = current.port;
      }
      get port() { return this.#port; }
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
    tag(AudioWorkletProcessor, 'AudioWorkletProcessor');
    def(g, 'AudioWorkletProcessor', AudioWorkletProcessor);
    def(g, 'registerProcessor', function registerProcessor(name, ctor) { workletRegister(name, ctor, arguments.length); });
    publishMembers();
  }
