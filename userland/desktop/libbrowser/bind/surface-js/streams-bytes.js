// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // The byte streams of the Streams standard: ReadableByteStreamController, ReadableStreamBYOBReader,
  // ReadableStreamBYOBRequest, the byte queue and the pull-into descriptors, and the tee of a byte stream.  The
  // functions follow the standard's abstract operations by name.  The stream itself and its default reader are
  // bind/prelude/streams.js's; host.internals() gives what of them and of the built-ins this group uses, and streams.js
  // reaches the group's part of a byte stream through the object "internal".  The source names no global and calls no
  // method of a built-in prototype; queues are linked lists, so that nothing a page put on Array.prototype is reached.
  var call = host.call;
  var create = host.create;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var RangeError = host.RangeError;
  var records = host.registry(new host.WeakMap());
  var io = host.internals();

  var CONTROLLER = 'controller';
  var READER = 'reader';
  var REQUEST = 'request';
  var CONTROLLER_NAME = 'ReadableByteStreamController';
  var READER_NAME = 'ReadableStreamBYOBReader';
  var REQUEST_NAME = 'ReadableStreamBYOBRequest';

  function isObject(value) {
    return value !== null && (typeof value === 'object' || typeof value === 'function');
  }

  function failed(method, type) {
    return `Failed to execute '${method}' on '${type}': `;
  }

  // ---- Queues

  function queueNew() {
    return { __proto__: null, head: null, tail: null, length: 0 };
  }

  function queuePush(queue, value) {
    var node = { __proto__: null, value: value, next: null };
    if (queue.tail !== null) queue.tail.next = node;
    else queue.head = node;
    queue.tail = node;
    queue.length++;
  }

  function queueShift(queue) {
    var node = queue.head;
    queue.head = node.next;
    if (queue.head === null) queue.tail = null;
    queue.length--;
    return node.value;
  }

  function queueClear(queue) {
    queue.head = null;
    queue.tail = null;
    queue.length = 0;
  }

  // ---- Records

  // A stream here is the record that streams.js keeps of it, and a reader the record of the reader; io.objectOf gives the
  // object a page has.
  function recordOf(object) {
    return isObject(object) ? call(weakMapGet, records, object) : undefined;
  }

  function need(receiver, kind) {
    var record = recordOf(receiver);
    if (record === undefined || record.kind !== kind) throw new TypeError('Illegal invocation');
    return record;
  }

  function attach(object, name, record) {
    call(weakMapSet, records, object, record);
    host.brand(object, name);
    return object;
  }

  function make(name, record) {
    return attach(create(host.prototype(name)), name, record);
  }

  // The controller's record of a byte stream.
  function controllerOf(stream) {
    return call(weakMapGet, records, stream.controller);
  }

  function hasDefaultReader(stream) {
    return stream.reader !== null && !stream.reader.byob;
  }

  function hasByobReader(stream) {
    return stream.reader !== null && stream.reader.byob;
  }

  // ---- The controller

  function getDesiredSize(c) {
    var state = c.stream.state;
    if (state === 'errored') return null;
    if (state === 'closed') return 0;
    return c.hwm - c.total;
  }

  function shouldCallPull(c) {
    var stream = c.stream;
    if (stream.state !== 'readable' || c.closeRequested || !c.started) return false;
    if ((hasDefaultReader(stream) || hasByobReader(stream)) && io.numRequests(stream.reader) > 0) return true;
    return getDesiredSize(c) > 0;
  }

  function callPullIfNeeded(c) {
    var result;
    if (!shouldCallPull(c)) return;
    if (c.pulling) {
      c.pullAgain = true;
      return;
    }
    c.pulling = true;
    try {
      result = io.resolve(c.pull !== undefined ? io.callAs(c.by, c.pull, c.source, c.object) : undefined);
    } catch (e) {
      c.pulling = false;
      error(c, e);
      return;
    }
    io.then(result, function () {
      c.pulling = false;
      if (c.pullAgain) {
        c.pullAgain = false;
        callPullIfNeeded(c);
      }
    }, function (e) { error(c, e); });
  }

  function invalidateRequest(c) {
    var record;
    if (c.byobRequest === null) return;
    record = recordOf(c.byobRequest);
    record.controller = null;
    record.view = null;
    c.byobRequest = null;
  }

  function clearPendingPullIntos(c) {
    invalidateRequest(c);
    queueClear(c.pending);
  }

  function resetQueue(c) {
    queueClear(c.queue);
    c.total = 0;
  }

  function clearAlgorithms(c) {
    c.pull = undefined;
    c.cancel = undefined;
  }

  // What erroring the stream does to the controller (streams.js's error of a stream runs it too).
  function errorSteps(c) {
    clearPendingPullIntos(c);
    resetQueue(c);
    clearAlgorithms(c);
  }

  function error(c, e) {
    if (c.stream.state !== 'readable') return;
    errorSteps(c);
    io.error(c.stream, e);
  }

  function closeController(c) {
    var first, e;
    if (c.closeRequested || c.stream.state !== 'readable') return;
    if (c.total > 0) {
      c.closeRequested = true;
      return;
    }
    if (c.pending.length > 0) {
      first = c.pending.head.value;
      if (first.filled % first.elementSize !== 0) {
        e = new TypeError('Insufficient bytes to fill elements in the given buffer');
        error(c, e);
        throw e;
      }
    }
    clearAlgorithms(c);
    io.close(c.stream);
  }

  function enqueueChunk(c, buffer, offset, length) {
    queuePush(c.queue, { __proto__: null, buffer: buffer, offset: offset, length: length });
    c.total += length;
  }

  function enqueueClonedChunk(c, buffer, offset, length) {
    var copy;
    try {
      copy = io.clone(buffer, offset, length);
    } catch (e) {
      error(c, e);
      throw e;
    }
    enqueueChunk(c, copy, 0, length);
  }

  function shiftPullInto(c) {
    return queueShift(c.pending);
  }

  function enqueueDetachedPullInto(c, descriptor) {
    if (descriptor.filled > 0) enqueueClonedChunk(c, descriptor.buffer, descriptor.offset, descriptor.filled);
    shiftPullInto(c);
  }

  function handleQueueDrain(c) {
    if (c.total === 0 && c.closeRequested) {
      clearAlgorithms(c);
      io.close(c.stream);
      return;
    }
    callPullIfNeeded(c);
  }

  function fillReadRequestFromQueue(c, resolve) {
    var entry = queueShift(c.queue);
    var view;
    c.total -= entry.length;
    handleQueueDrain(c);
    view = io.make(io.Uint8Array, entry.buffer, entry.offset, entry.length);
    resolve(view);
  }

  function processReadRequestsFromQueue(c) {
    var stream = c.stream;
    while (hasDefaultReader(stream) && io.numRequests(stream.reader) > 0) {
      if (c.total === 0) return;
      fillReadRequestFromQueue(c, function (view) { io.fulfill(stream.reader, view, false); });
    }
  }

  // Copies what the queue holds into a pull-into descriptor; whether the descriptor has its minimum now.
  function fillPullIntoFromQueue(c, descriptor) {
    var space = descriptor.length - descriptor.filled;
    var copy = c.total < space ? c.total : space;
    var filled = descriptor.filled + copy;
    var aligned = filled - filled % descriptor.elementSize;
    var ready = false;
    var remaining = copy;
    var head, n;
    if (aligned >= descriptor.minimum) {
      remaining = aligned - descriptor.filled;
      ready = true;
    }
    while (remaining > 0) {
      head = c.queue.head.value;
      n = remaining < head.length ? remaining : head.length;
      io.copy(head.buffer, head.offset, descriptor.buffer, descriptor.offset + descriptor.filled, n);
      if (head.length === n) {
        queueShift(c.queue);
      } else {
        head.offset += n;
        head.length -= n;
      }
      c.total -= n;
      descriptor.filled += n;
      remaining -= n;
    }
    return ready;
  }

  function processPullIntosFromQueue(c) {
    var filled = queueNew();
    var descriptor;
    while (c.pending.length > 0) {
      if (c.total === 0) break;
      descriptor = c.pending.head.value;
      if (fillPullIntoFromQueue(c, descriptor)) {
        shiftPullInto(c);
        queuePush(filled, descriptor);
      }
    }
    return filled;
  }

  function convertPullInto(descriptor) {
    var buffer = io.transfer(descriptor.buffer);
    return io.make(descriptor.ctor, buffer, descriptor.offset, descriptor.filled / descriptor.elementSize);
  }

  function commitPullInto(stream, descriptor) {
    var done = stream.state === 'closed';
    var view = convertPullInto(descriptor);
    if (stream.reader !== null && stream.reader !== undefined && io.numRequests(stream.reader) > 0) io.fulfill(stream.reader, view, done);
  }

  function commitAll(stream, filled) {
    while (filled.length > 0) commitPullInto(stream, queueShift(filled));
  }

  function respondInClosedState(c, first) {
    var stream = c.stream;
    var filled = queueNew();
    var count;
    if (first.readerType === 'none') shiftPullInto(c);
    if (!hasByobReader(stream)) return;
    count = io.numRequests(stream.reader);
    while (filled.length < count && c.pending.length > 0) queuePush(filled, shiftPullInto(c));
    commitAll(stream, filled);
  }

  function respondInReadableState(c, written, first) {
    var remainder, end, filled;
    first.filled += written;
    if (first.readerType === 'none') {
      enqueueDetachedPullInto(c, first);
      commitAll(c.stream, processPullIntosFromQueue(c));
      return;
    }
    if (first.filled < first.minimum) return;
    shiftPullInto(c);
    remainder = first.filled % first.elementSize;
    if (remainder > 0) {
      end = first.offset + first.filled;
      enqueueClonedChunk(c, first.buffer, end - remainder, remainder);
      first.filled -= remainder;
    }
    filled = processPullIntosFromQueue(c);
    commitPullInto(c.stream, first);
    commitAll(c.stream, filled);
  }

  function respondInternal(c, written) {
    var first = c.pending.head.value;
    invalidateRequest(c);
    if (c.stream.state === 'closed') respondInClosedState(c, first);
    else respondInReadableState(c, written, first);
    callPullIfNeeded(c);
  }

  // ReadableByteStreamControllerEnqueue, of a view's buffer, offset and length (checked before).
  function enqueue(c, chunk) {
    var info = io.view(chunk);
    var buffer, first, descriptorReader;
    if (io.detached(info.buffer)) throw new TypeError(failed('enqueue', CONTROLLER_NAME) + 'chunk\'s buffer is detached');
    buffer = io.transfer(info.buffer);
    if (c.pending.length > 0) {
      first = c.pending.head.value;
      if (io.detached(first.buffer))
        throw new TypeError(failed('enqueue', CONTROLLER_NAME) + 'byobRequest\'s buffer is detached');
      invalidateRequest(c);
      first.buffer = io.transfer(first.buffer);
      descriptorReader = first.readerType;
      if (descriptorReader === 'none') enqueueDetachedPullInto(c, first);
    }
    if (hasDefaultReader(c.stream)) {
      processReadRequestsFromQueue(c);
      if (io.numRequests(c.stream.reader) === 0) {
        enqueueChunk(c, buffer, info.byteOffset, info.byteLength);
      } else {
        if (c.pending.length > 0) shiftPullInto(c);
        io.fulfill(c.stream.reader, io.make(io.Uint8Array, buffer, info.byteOffset, info.byteLength), false);
      }
    } else if (hasByobReader(c.stream)) {
      enqueueChunk(c, buffer, info.byteOffset, info.byteLength);
      commitAll(c.stream, processPullIntosFromQueue(c));
    } else {
      enqueueChunk(c, buffer, info.byteOffset, info.byteLength);
    }
    callPullIfNeeded(c);
  }

  function getRequest(c) {
    var first, view;
    if (c.byobRequest === null && c.pending.length > 0) {
      first = c.pending.head.value;
      view = io.make(io.Uint8Array, first.buffer, first.offset + first.filled, first.length - first.filled);
      c.byobRequest = make(REQUEST_NAME, { __proto__: null, kind: REQUEST, controller: c, view: view });
    }
    return c.byobRequest;
  }

  // The [[PullSteps]] of a read of the default reader.
  function pullSteps(c, resolve, reject) {
    var buffer, size;
    if (c.total > 0) {
      fillReadRequestFromQueue(c, function (view) { resolve({ value: view, done: false }); });
      return;
    }
    size = c.autoAllocate;
    if (size !== undefined) {
      try {
        buffer = io.allocate(size);
      } catch (e) {
        error(c, e);
        reject(e);
        return;
      }
      queuePush(c.pending, { __proto__: null, buffer: buffer, capacity: size, offset: 0, length: size, filled: 0, minimum: 1, elementSize: 1, ctor: io.Uint8Array, readerType: 'default' });
    }
    io.addRequest(c.stream.reader, resolve, reject);
    callPullIfNeeded(c);
  }

  // ReadableByteStreamControllerPullInto, for a read of the BYOB reader.
  function pullInto(c, info, minimum, resolve, reject) {
    var elementSize = info.elementSize;
    var descriptor, buffer, view, e;
    try {
      buffer = io.transfer(info.buffer);
    } catch (x) {
      reject(x);
      return;
    }
    descriptor = {
      __proto__: null, buffer: buffer, capacity: io.bufferLength(buffer), offset: info.byteOffset, length: info.byteLength, filled: 0, minimum: minimum * elementSize,
      elementSize: elementSize, ctor: info.ctor, readerType: 'byob'
    };
    if (c.pending.length > 0) {
      queuePush(c.pending, descriptor);
      io.addRequest(c.stream.reader, resolve, reject);
      return;
    }
    if (c.stream.state === 'closed') {
      resolve({ value: io.make(info.ctor, descriptor.buffer, descriptor.offset, 0), done: true });
      return;
    }
    if (c.total > 0) {
      if (fillPullIntoFromQueue(c, descriptor)) {
        view = convertPullInto(descriptor);
        handleQueueDrain(c);
        resolve({ value: view, done: false });
        return;
      }
      if (c.closeRequested) {
        e = new TypeError('Insufficient bytes to fill elements in the given buffer');
        error(c, e);
        reject(e);
        return;
      }
    }
    queuePush(c.pending, descriptor);
    io.addRequest(c.stream.reader, resolve, reject);
    callPullIfNeeded(c);
  }

  // The [[CancelSteps]]; what the source's cancel gives (streams.js has closed the stream).
  function cancelSteps(c, reason) {
    var reader = c.stream.reader;
    var cancel = c.cancel;
    if (reader !== null && reader !== undefined && reader.byob) {
      while (io.numRequests(reader) > 0) io.fulfill(reader, undefined, true);
    }
    clearPendingPullIntos(c);
    resetQueue(c);
    clearAlgorithms(c);
    return cancel !== undefined ? io.callAs(c.by, cancel, c.source, reason) : undefined;
  }

  // The [[ReleaseSteps]] of the reader.
  function releaseSteps(c) {
    var first;
    if (c.pending.length > 0) {
      first = c.pending.head.value;
      first.readerType = 'none';
      queueClear(c.pending);
      queuePush(c.pending, first);
    }
  }

  // ---- What streams.js calls

  // A controller for a byte stream (streams.js sets it as the stream's before start runs).
  function createController(stream, source, pull, cancel, by, highWaterMark, autoAllocate) {
    var c = {
      __proto__: null, kind: CONTROLLER, stream: stream, object: null, source: source, pull: pull, cancel: cancel, by: by,
      hwm: highWaterMark, autoAllocate: autoAllocate, started: false, pulling: false, pullAgain: false, closeRequested: false,
      queue: queueNew(), total: 0, byobRequest: null, pending: queueNew()
    };
    c.object = make(CONTROLLER_NAME, c);
    return c.object;
  }

  function start(controller, startMethod) {
    var c = recordOf(controller);
    var result = startMethod !== undefined ? io.callAs(c.by, startMethod, c.source, c.object) : undefined;
    io.then(io.resolve(result), function () {
      c.started = true;
      callPullIfNeeded(c);
    }, function (e) { error(c, e); });
  }

  // The prelude's own chunks (a fetch's or a Blob's bytes), with nothing a page replaced between.
  function controllerEnqueue(controller, chunk) {
    var c = recordOf(controller);
    if (c.closeRequested || c.stream.state !== 'readable') throw new TypeError('The stream is not readable');
    enqueue(c, chunk);
  }

  // The end of the prelude's own bytes: a BYOB read still waiting is answered with the end.
  function controllerClose(c) {
    var first;
    closeController(c);
    if (c.stream.state !== 'closed' || c.pending.length === 0) return;
    first = c.pending.head.value;
    first.buffer = io.transfer(first.buffer);
    respondInternal(c, 0);
  }

  // ---- The BYOB reader

  function newReader(object, stream) {
    var record = { __proto__: null, kind: READER, record: io.byobRecord(stream) };
    return attach(object, READER_NAME, record);
  }

  function makeReader(stream) {
    return newReader(create(host.prototype(READER_NAME)), stream);
  }

  // ReadableStreamBYOBReaderRead: the reader's record (streams.js's), a view's facts, the minimum in elements.
  function readInto(reader, info, minimum, resolve, reject) {
    var stream = reader.stream;
    stream.disturbed = true;
    if (stream.state === 'errored') {
      reject(stream.storedError);
      return;
    }
    pullInto(controllerOf(stream), info, minimum, resolve, reject);
  }

  function toMinimum(value) {
    var n;
    if (value === undefined) return 1;
    n = +value;
    if (n !== n || n === 1 / 0 || n === -1 / 0) throw new TypeError(failed('read', READER_NAME) + 'Failed to read the \'min\' property from \'ReadableStreamBYOBReaderReadOptions\': Value is not of type \'unsigned long long\'.');
    n -= n % 1;
    if (n < 0 || n > 9007199254740991) throw new TypeError(failed('read', READER_NAME) + 'Failed to read the \'min\' property from \'ReadableStreamBYOBReaderReadOptions\': Value is outside the \'unsigned long long\' value range.');
    return n;
  }

  function read(receiver, given, view, options, resolve, reject) {
    var record, info, minimum;
    record = need(receiver, READER).record;
    if (given < 1) throw new TypeError(failed('read', READER_NAME) + '1 argument required, but only 0 present.');
    info = io.view(view);
    if (info === null) throw new TypeError(failed('read', READER_NAME) + 'parameter 1 is not of type \'ArrayBufferView\'.');
    if (options !== undefined && options !== null && !isObject(options))
      throw new TypeError(failed('read', READER_NAME) + 'The provided value is not of type \'ReadableStreamBYOBReaderReadOptions\'.');
    minimum = toMinimum(options === undefined || options === null ? undefined : options.min);
    info = io.view(view);
    if (info.byteLength === 0)
      throw new TypeError(failed('read', READER_NAME) + 'This readable stream reader cannot be used to read as the view has byte length equal to 0');
    if (io.detached(info.buffer) || io.bufferLength(info.buffer) === 0)
      throw new TypeError(failed('read', READER_NAME) + 'This readable stream reader cannot be used to read as the viewed array buffer has 0 byte length or is detached');
    if (minimum === 0) throw new TypeError(failed('read', READER_NAME) + 'min cannot be 0');
    if (minimum > info.length) throw new RangeError(failed('read', READER_NAME) + 'min cannot be larger than view\'s length');
    if (record.stream === null || record.stream === undefined)
      throw new TypeError(failed('read', READER_NAME) + 'This reader has released its stream, and cannot read from it');
    readInto(record, info, minimum, resolve, reject);
  }

  // ---- The BYOB request

  function respond(receiver, given, written) {
    var record = need(receiver, REQUEST);
    var c, first, n;
    if (given < 1) throw new TypeError(failed('respond', REQUEST_NAME) + '1 argument required, but only 0 present.');
    n = +written;
    if (n !== n || n === 1 / 0 || n === -1 / 0) throw new TypeError(failed('respond', REQUEST_NAME) + 'Value is not of type \'unsigned long long\'.');
    n -= n % 1;
    if (n < 0 || n > 9007199254740991) throw new TypeError(failed('respond', REQUEST_NAME) + 'Value is outside the \'unsigned long long\' value range.');
    c = record.controller;
    if (c === null) throw new TypeError(failed('respond', REQUEST_NAME) + 'Cannot respond to an invalidated ReadableStreamBYOBRequest');
    if (io.detached(io.view(record.view).buffer)) throw new TypeError(failed('respond', REQUEST_NAME) + 'The buffer of the view is detached');
    first = c.pending.head.value;
    if (c.stream.state === 'closed') {
      if (n !== 0) throw new TypeError(failed('respond', REQUEST_NAME) + 'bytes written must be 0 when the stream is closed');
    } else {
      if (n === 0) throw new TypeError(failed('respond', REQUEST_NAME) + 'bytes written is 0');
      if (first.filled + n > first.length) throw new RangeError(failed('respond', REQUEST_NAME) + 'available read buffer is too small for specified number of bytes');
    }
    first.buffer = io.transfer(first.buffer);
    respondInternal(c, n);
  }

  function respondWithNewView(receiver, given, view) {
    var record = need(receiver, REQUEST);
    var method = failed('respondWithNewView', REQUEST_NAME);
    var c, first, info;
    if (given < 1) throw new TypeError(method + '1 argument required, but only 0 present.');
    info = io.view(view);
    if (info === null) throw new TypeError(method + 'parameter 1 is not of type \'ArrayBufferView\'.');
    c = record.controller;
    if (c === null) throw new TypeError(method + 'Cannot respond to an invalidated ReadableStreamBYOBRequest');
    if (io.detached(info.buffer)) throw new TypeError(method + 'The buffer of the view is detached');
    newViewRespond(c, info, method);
  }

  // ReadableByteStreamControllerRespondWithNewView.
  function newViewRespond(c, info, method) {
    var first = c.pending.head.value;
    if (c.stream.state === 'closed') {
      if (info.byteLength !== 0) throw new TypeError(method + 'The view\'s length must be 0 when the stream is closed');
    } else if (info.byteLength === 0) {
      throw new TypeError(method + 'The view\'s length must be greater than 0');
    }
    if (first.offset + first.filled !== info.byteOffset) throw new RangeError(method + 'The region specified by view does not match byobRequest');
    if (first.capacity !== io.bufferLength(info.buffer)) throw new RangeError(method + 'The buffer of view has different capacity than byobRequest');
    if (first.filled + info.byteLength > first.length) throw new RangeError(method + 'The region specified by view is larger than byobRequest');
    first.buffer = io.transfer(info.buffer);
    respondInternal(c, info.byteLength);
  }

  // ---- ReadableByteStreamTee

  function tee(stream) {
    var reader = io.defaultReader(stream);
    var byob = null;
    var reading = false;
    var readAgain = [false, false];
    var canceled = [false, false];
    var reasons = [undefined, undefined];
    var branches = [undefined, undefined];
    var controllers = [undefined, undefined];
    var cancelResolve, cancelPromise;
    cancelPromise = io.promise(function (resolve) { cancelResolve = resolve; });

    // The record of the reader in use: the default reader, or the BYOB reader's.
    function current() {
      return byob !== null ? byob : reader;
    }

    function forwardReaderError(thisReader) {
      io.then(thisReader.closedPromise, undefined, function (e) {
        if (thisReader !== current()) return;
        error(controllers[0], e);
        error(controllers[1], e);
        if (!canceled[0] || !canceled[1]) cancelResolve(undefined);
      });
    }

    function cloneOf(chunk) {
      var info = io.view(chunk);
      return io.make(io.Uint8Array, io.clone(info.buffer, info.byteOffset, info.byteLength), 0, info.byteLength);
    }

    // A clone failed: both branches are errored and the stream is cancelled.
    function cloneFailed(e) {
      error(controllers[0], e);
      error(controllers[1], e);
      cancelResolve(io.cancel(stream, e));
    }

    function pullAgainAfter() {
      reading = false;
      if (readAgain[0]) pull(0);
      else if (readAgain[1]) pull(1);
    }

    function pullWithDefaultReader() {
      if (byob !== null) {
        io.release(byob);
        byob = null;
        reader = io.defaultReader(stream);
        forwardReaderError(reader);
      }
      io.read(reader, function (result) {
        var chunk, other, i;
        if (result.done) {
          reading = false;
          for (i = 0; i < 2; i++) if (!canceled[i]) closeController(controllers[i]);
          for (i = 0; i < 2; i++) if (controllers[i].pending.length > 0) respondBytes(controllers[i], 0);
          if (!canceled[0] || !canceled[1]) cancelResolve(undefined);
          return;
        }
        io.then(io.resolve(undefined), function () {
          readAgain[0] = false;
          readAgain[1] = false;
          chunk = result.value;
          other = chunk;
          if (!canceled[0] && !canceled[1]) {
            try {
              other = cloneOf(chunk);
            } catch (e) {
              cloneFailed(e);
              return;
            }
          }
          if (!canceled[0]) enqueue(controllers[0], chunk);
          if (!canceled[1]) enqueue(controllers[1], other);
          pullAgainAfter();
        });
      }, function () { reading = false; });
    }

    function pullWithByobReader(view, forSecond) {
      var mine = forSecond ? 1 : 0;
      var theirs = 1 - mine;
      if (byob === null) {
        io.release(reader);
        byob = io.byobRecord(stream);
        forwardReaderError(byob);
      }
      readInto(byob, io.view(view), 1, function (result) {
        var chunk = result.value;
        var clone;
        if (result.done) {
          reading = false;
          if (!canceled[mine]) closeController(controllers[mine]);
          if (!canceled[theirs]) closeController(controllers[theirs]);
          if (chunk !== undefined) {
            if (!canceled[mine]) respondView(controllers[mine], chunk);
            if (!canceled[theirs] && controllers[theirs].pending.length > 0) respondBytes(controllers[theirs], 0);
          }
          if (!canceled[0] || !canceled[1]) cancelResolve(undefined);
          return;
        }
        io.then(io.resolve(undefined), function () {
          readAgain[0] = false;
          readAgain[1] = false;
          if (!canceled[theirs]) {
            try {
              clone = cloneOf(chunk);
            } catch (e) {
              cloneFailed(e);
              return;
            }
            if (!canceled[mine]) respondView(controllers[mine], chunk);
            enqueue(controllers[theirs], clone);
          } else if (!canceled[mine]) {
            respondView(controllers[mine], chunk);
          }
          pullAgainAfter();
        });
      }, function () { reading = false; });
    }

    // Respond and RespondWithNewView of a branch, as the branch's controller does them.
    function respondBytes(c, written) {
      var first = c.pending.head.value;
      first.buffer = io.transfer(first.buffer);
      respondInternal(c, written);
    }

    function respondView(c, view) {
      newViewRespond(c, io.view(view), '');
    }

    function pull(index) {
      var request;
      if (reading) {
        readAgain[index] = true;
        return io.resolve(undefined);
      }
      reading = true;
      request = getRequest(controllers[index]);
      if (request === null) pullWithDefaultReader();
      else pullWithByobReader(recordOf(request).view, index === 1);
      return io.resolve(undefined);
    }

    function cancelBranch(index, reason) {
      canceled[index] = true;
      reasons[index] = reason;
      if (canceled[1 - index]) cancelResolve(io.cancel(stream, [reasons[0], reasons[1]]));
      return cancelPromise;
    }

    branches[0] = io.byteStream(function () { return pull(0); }, function (reason) { return cancelBranch(0, reason); });
    branches[1] = io.byteStream(function () { return pull(1); }, function (reason) { return cancelBranch(1, reason); });
    controllers[0] = controllerOf(branches[0]);
    controllers[1] = controllerOf(branches[1]);
    forwardReaderError(reader);
    return [io.objectOf(branches[0]), io.objectOf(branches[1])];
  }

  // ---- The members of the interfaces

  // Runs an operation that gives a promise: what it throws rejects the promise.
  function promised(operation) {
    return io.promise(function (resolve, reject) { operation(resolve, reject); });
  }

  return {
    internal: {
      createController: createController,
      start: start,
      enqueue: controllerEnqueue,
      close: function (controller) { controllerClose(recordOf(controller)); },
      error: function (controller, e) { error(recordOf(controller), e); },
      pullSteps: function (controller, resolve, reject) { pullSteps(recordOf(controller), resolve, reject); },
      cancel: function (controller, reason) { return cancelSteps(recordOf(controller), reason); },
      errorSteps: function (controller) { errorSteps(recordOf(controller)); },
      releaseSteps: function (controller) { releaseSteps(recordOf(controller)); },
      newReader: makeReader,
      tee: tee
    },
    ReadableByteStreamController: {
      construct: function () { throw new TypeError(`Failed to construct '${CONTROLLER_NAME}': Illegal constructor`); },
      get_byobRequest: function (receiver) { return getRequest(need(receiver, CONTROLLER)); },
      get_desiredSize: function (receiver) { return getDesiredSize(need(receiver, CONTROLLER)); },
      close: function (receiver) {
        var c = need(receiver, CONTROLLER);
        if (c.closeRequested || c.stream.state !== 'readable')
          throw new TypeError(failed('close', CONTROLLER_NAME) + 'The stream is not in a state that permits close');
        closeController(c);
      },
      enqueue: function (receiver, chunk) {
        var c = need(receiver, CONTROLLER);
        var method = failed('enqueue', CONTROLLER_NAME);
        var info;
        if (arguments.length < 2) throw new TypeError(method + '1 argument required, but only 0 present.');
        info = io.view(chunk);
        if (info === null) throw new TypeError(method + 'parameter 1 is not of type \'ArrayBufferView\'.');
        if (info.byteLength === 0 || io.bufferLength(info.buffer) === 0) throw new TypeError(method + 'chunk is empty');
        if (c.closeRequested || c.stream.state !== 'readable') throw new TypeError(method + 'stream is not readable');
        enqueue(c, chunk);
      },
      error: function (receiver, e) { error(need(receiver, CONTROLLER), e); }
    },
    ReadableStreamBYOBReader: {
      construct: function (object, stream) {
        var method = 'Failed to construct \'ReadableStreamBYOBReader\': ', s;
        if (arguments.length < 2) throw new TypeError(method + '1 argument required, but only 0 present.');
        s = io.streamOf(stream);
        if (s === undefined) throw new TypeError(method + 'parameter 1 is not of type \'ReadableStream\'.');
        if (!s.bytes) throw new TypeError(method + 'Cannot use a BYOB reader with a non-byte stream');
        if (s.reader !== null) throw new TypeError(method + 'The stream is locked: another reader holds it');
        newReader(object, s);
      },
      get_closed: function (receiver) {
        return promised(function (resolve) { resolve(need(receiver, READER).record.closedPromise); });
      },
      read: function (receiver, view, options) {
        var given = arguments.length - 1;
        return promised(function (resolve, reject) { read(receiver, given, view, options, resolve, reject); });
      },
      releaseLock: function (receiver) {
        var record = need(receiver, READER).record;
        if (record.stream !== null && record.stream !== undefined) io.release(record);
      },
      cancel: function (receiver, reason) {
        return promised(function (resolve) {
          var record = need(receiver, READER).record;
          if (record.stream === null || record.stream === undefined)
            throw new TypeError(failed('cancel', READER_NAME) + 'This reader has released its stream, and cannot cancel it');
          resolve(io.cancel(record.stream, reason));
        });
      }
    },
    ReadableStreamBYOBRequest: {
      construct: function () { throw new TypeError(`Failed to construct '${REQUEST_NAME}': Illegal constructor`); },
      get_view: function (receiver) { return need(receiver, REQUEST).view; },
      respond: function (receiver, written) { respond(receiver, arguments.length - 1, written); },
      respondWithNewView: function (receiver, view) { respondWithNewView(receiver, arguments.length - 1, view); }
    }
  };
})
