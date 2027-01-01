// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- ReadableStream: the default stream, with its default reader and default controller ; WritableStream, TransformStream, piping and the text and queuing strategy classes follow it
  (function () {
    var TOKEN = {};
    // Each object of this part has one record of its state in a private slot that a page cannot see, and the functions below
    // take the records; a record's self is its object.  The slot is also the check of a receiver.  The record of a default
    // controller also holds its underlying source: { source, pull, cancel, size, t: native.incumbent() of the script that
    // made the stream }, whose methods run with the realm of that script as the incumbent (HTML's callback context); the
    // records of a writable stream's and of a transform stream's controllers do the same.  A stream's record holds its
    // controller's record, or the controller object of a byte stream, and the record of its reader or writer.
    var RS_SLOT = PRIVATE_SLOT('ReadableStream'), RSR_SLOT = PRIVATE_SLOT('ReadableStreamDefaultReader'),
        RSC_SLOT = PRIVATE_SLOT('ReadableStreamDefaultController'), WS_SLOT = PRIVATE_SLOT('WritableStream'),
        WSW_SLOT = PRIVATE_SLOT('WritableStreamDefaultWriter'), WSC_SLOT = PRIVATE_SLOT('WritableStreamDefaultController'),
        TS_SLOT = PRIVATE_SLOT('TransformStream'), TSC_SLOT = PRIVATE_SLOT('TransformStreamDefaultController'),
        COUNT_SLOT = PRIVATE_SLOT('CountQueuingStrategy'), LENGTH_SLOT = PRIVATE_SLOT('ByteLengthQueuingStrategy');
    function need(slot, self) {
      var record = slot.get(self);
      if (record === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
      return record;
    }
    // The part of byte streams (type: 'bytes') is the script group "streams-bytes" (bind/surface-js/streams-bytes.js),
    // taken when a window first needs it.  A byte stream's record has bytes set, and its controller is the group's.
    var BYTES = null;
    function bytes() {
      if (BYTES === null) BYTES = native.surfaceGroup('streams-bytes').internal;
      return BYTES;
    }
    function noop() { }
    function rsReject(e) { return PROMISE_REJECT(e); }
    function rsClose(stream) {
      var reader = stream.reader, requests;
      stream.state = 'closed';
      if (reader) {
        // The reads of a BYOB reader wait on: its byobRequest is what answers them.
        if (!reader.byob) {
          requests = reader.requests;
          reader.requests = [];
          requests.forEach(function (r) { r.resolve({ value: undefined, done: true }); });
        }
        reader.closedResolve(undefined);
      }
    }
    function rsError(stream, e) {
      var reader = stream.reader, requests, c = stream.controller;
      stream.state = 'errored';
      stream.storedError = e;
      if (stream.bytes) bytes().errorSteps(c);
      else {
        c.queue = [];
        c.queueTotalSize = 0;
      }
      if (reader) {
        requests = reader.requests;
        reader.requests = [];
        requests.forEach(function (r) { r.reject(e); });
        reader.closedReject(e);
      }
    }
    function desiredSize(c) {
      var s = c.stream;
      if (s.state === 'errored') return null;
      if (s.state === 'closed') return 0;
      return c.hwm - c.queueTotalSize;
    }
    function shouldCallPull(c) {
      var s = c.stream;
      if (s.state !== 'readable' || c.closeRequested || !c.started) return false;
      if (s.reader && s.reader.requests.length > 0) return true;
      return desiredSize(c) > 0;
    }
    function callPullIfNeeded(c) {
      var result;
      if (!shouldCallPull(c)) return;
      if (c.pulling) { c.pullAgain = true; return; }
      c.pulling = true;
      try { result = PROMISE_RESOLVE(c.pull ? native.callAs(c.t, c.pull, c.source, c.self) : undefined); } catch (e) { c.pulling = false; rcError(c, e); return; }
      PROMISE_THEN(result, function () {
        c.pulling = false;
        if (c.pullAgain) { c.pullAgain = false; callPullIfNeeded(c); }
      }, function (e) { rcError(c, e); });
    }
    function rsCancel(stream, reason) {
      var c = stream.controller, result;
      stream.disturbed = true;
      if (stream.state === 'closed') return PROMISE_RESOLVE(undefined);
      if (stream.state === 'errored') return rsReject(stream.storedError);
      rsClose(stream);
      if (stream.bytes) {
        try { result = bytes().cancel(c, reason); } catch (e) { return rsReject(e); }
      } else {
        c.queue = [];
        c.queueTotalSize = 0;
        try { result = c.cancel ? native.callAs(c.t, c.cancel, c.source, reason) : undefined; } catch (e) { return rsReject(e); }
      }
      return PROMISE_THEN(PROMISE_RESOLVE(result), function () { return undefined; });
    }
    // Reads a chunk and hands the result to resolve({ value, done }) or reject(e), with no promise in between.
    function rsReadWith(reader, resolve, reject) {
      var s = reader.stream, c, entry;
      if (!s) { reject(new TypeError('This reader has released its stream, and cannot read from it')); return; }
      s.disturbed = true;
      if (s.state === 'closed') { resolve({ value: undefined, done: true }); return; }
      if (s.state === 'errored') { reject(s.storedError); return; }
      if (s.bytes) { bytes().pullSteps(s.controller, resolve, reject); return; }
      c = s.controller;
      if (c.queue.length > 0) {
        entry = c.queue.shift();
        c.queueTotalSize -= entry.size;
        if (c.queueTotalSize < 0) c.queueTotalSize = 0;
        if (c.closeRequested && c.queue.length === 0) rsClose(s);
        else callPullIfNeeded(c);
        resolve({ value: entry.value, done: false });
        return;
      }
      reader.requests.push({ resolve: resolve, reject: reject });
      callPullIfNeeded(c);
    }
    function rsRead(reader) {
      return new SAFE_PROMISE(function (resolve, reject) { rsReadWith(reader, resolve, reject); });
    }
    function rsReleaseReader(reader) {
      var s = reader.stream, e, requests;
      if (!s) return;
      if (s.bytes) bytes().releaseSteps(s.controller);
      e = new TypeError(reader.byob ? 'Releasing BYOB reader' : 'This reader has released its stream, and no longer learns when it closes');
      if (s.state === 'readable') reader.closedReject(e);
      else { reader.closedPromise = PROMISE_REJECT(e); PROMISE_THEN(reader.closedPromise, undefined, noop); }
      requests = reader.requests;
      reader.requests = [];
      requests.forEach(function (r) { r.reject(e); });
      s.reader = null;
      reader.stream = null;
    }
    function rcCanCloseOrEnqueue(c) { return !c.closeRequested && c.stream.state === 'readable'; }
    function rcEnqueue(c, chunk) {
      var s = c.stream, request, size = 1;
      if (s.reader && s.reader.requests.length > 0) {
        request = s.reader.requests.shift();
        request.resolve({ value: chunk, done: false });
      } else {
        try {
          if (c.size) size = Number(native.callAs(c.t, c.size, undefined, chunk));
          if (!isFinite(size) || size < 0) throw new RangeError('The size a queuing strategy gives a chunk has to be a finite number of 0 or more');
        } catch (e) { rcError(c, e); throw e; }
        c.queue.push({ value: chunk, size: size });
        c.queueTotalSize += size;
      }
      callPullIfNeeded(c);
    }
    function rcClose(c) {
      if (!rcCanCloseOrEnqueue(c)) return;
      c.closeRequested = true;
      if (c.queue.length === 0) rsClose(c.stream);
    }
    function rcError(c, e) {
      if (c.stream.state === 'readable') rsError(c.stream, e);
    }
    // autoAllocateChunkSize as Web IDL's [EnforceRange] unsigned long long.
    function autoAllocateOf(value) {
      var n;
      if (value === undefined) return undefined;
      n = +value;
      if (n !== n || n === Infinity || n === -Infinity || n - n % 1 < 0 || n - n % 1 > 9007199254740991)
        throw new TypeError("Failed to construct 'ReadableStream': Failed to read the 'autoAllocateChunkSize' property from 'UnderlyingSource': Value is outside the 'unsigned long long' value range.");
      n -= n % 1;
      if (n === 0) throw new TypeError("Failed to construct 'ReadableStream': autoAllocateChunkSize cannot be 0");
      return n;
    }
    function method(source, name) {
      var f = source[name];
      if (f !== undefined && typeof f !== 'function') throw new TypeError("Failed to construct 'ReadableStream': '" + name + "' must be a function");
      return f;
    }

    class ReadableStreamDefaultController {
      constructor(token = undefined, stream) {
        if (token !== TOKEN) throw new TypeError('Illegal constructor');
        BRAND_PLATFORM(this, 'ReadableStreamDefaultController');
        RSC_SLOT.put(this, { __proto__: null, self: this, stream: stream, queue: [], queueTotalSize: 0, started: false, pulling: false,
          pullAgain: false, closeRequested: false, hwm: 1, source: undefined, pull: undefined, cancel: undefined, size: undefined, t: undefined });
      }
      get desiredSize() { return desiredSize(need(RSC_SLOT, this)); }
      enqueue(chunk = undefined) {
        var c = need(RSC_SLOT, this);
        if (!rcCanCloseOrEnqueue(c)) throw new TypeError('Failed to execute \'enqueue\' on \'ReadableStreamDefaultController\': Cannot enqueue a chunk into a closed or closing stream');
        rcEnqueue(c, chunk);
      }
      close() {
        var c = need(RSC_SLOT, this);
        if (!rcCanCloseOrEnqueue(c)) throw new TypeError('Failed to execute \'close\' on \'ReadableStreamDefaultController\': The stream is not in a state that permits close');
        rcClose(c);
      }
      error(e = undefined) { rcError(need(RSC_SLOT, this), e); }
    }
    tag(ReadableStreamDefaultController, 'ReadableStreamDefaultController');
    def(g, 'ReadableStreamDefaultController', ReadableStreamDefaultController);

    // The record of a reader of the stream of a record, which takes it: the default reader's, or (self undefined, byob) the
    // one of the byte group's BYOB reader.
    function readerRecord(self, byob, s) {
      var reader = { __proto__: null, self: self, byob: byob, stream: s, requests: [], closedResolve: undefined, closedReject: undefined, closedPromise: undefined };
      reader.closedPromise = new SAFE_PROMISE(function (resolve, reject) { reader.closedResolve = resolve; reader.closedReject = reject; });
      PROMISE_THEN(reader.closedPromise, undefined, noop);
      s.reader = reader;
      if (s.state === 'closed') reader.closedResolve(undefined);
      else if (s.state === 'errored') reader.closedReject(s.storedError);
      return reader;
    }

    class ReadableStreamDefaultReader {
      constructor(stream) {
        var s = RS_SLOT.get(stream);
        if (s === undefined) throw new TypeError("Failed to construct 'ReadableStreamDefaultReader': parameter 1 is not of type 'ReadableStream'");
        if (s.reader !== null) throw new TypeError("Failed to construct 'ReadableStreamDefaultReader': The stream is locked: another reader holds it");
        BRAND_PLATFORM(this, 'ReadableStreamDefaultReader');
        RSR_SLOT.put(this, readerRecord(this, false, s));
      }
      get closed() {
        var reader = RSR_SLOT.get(this);
        return reader === undefined ? brandReject() : reader.closedPromise;
      }
      read() {
        var reader = RSR_SLOT.get(this);
        return reader === undefined ? brandReject() : rsRead(reader);
      }
      releaseLock() { rsReleaseReader(need(RSR_SLOT, this)); }
      cancel(reason = undefined) {
        var reader = RSR_SLOT.get(this);
        if (reader === undefined) return brandReject();
        if (!reader.stream) return rsReject(new TypeError('This reader has released its stream, and cannot cancel it'));
        return rsCancel(reader.stream, reason);
      }
    }
    tag(ReadableStreamDefaultReader, 'ReadableStreamDefaultReader');
    def(g, 'ReadableStreamDefaultReader', ReadableStreamDefaultReader);

    class ReadableStream {
      constructor(underlyingSource = undefined, strategy) {
        var source = underlyingSource === undefined || underlyingSource === null ? {} : underlyingSource, c, start, pull, cancel, hwm = 1, size, by,
            type, isByte = false, autoAllocate, s;
        if (typeof source !== 'object' && typeof source !== 'function') throw new TypeError("Failed to construct 'ReadableStream': The underlying source is not an object");
        type = source.type;
        if (type !== undefined) {
          if ('' + type !== 'bytes') throw new RangeError("Failed to construct 'ReadableStream': Invalid type is specified");
          isByte = true;
          hwm = 0;
          autoAllocate = autoAllocateOf(source.autoAllocateChunkSize);
          if (strategy !== undefined && strategy !== null && strategy.size !== undefined)
            throw new RangeError("Failed to construct 'ReadableStream': Cannot create byte stream with size() defined on the strategy");
        }
        if (strategy !== undefined && strategy !== null) {
          if (strategy.highWaterMark !== undefined) hwm = Number(strategy.highWaterMark);
          if (isNaN(hwm) || hwm < 0) throw new RangeError("Failed to construct 'ReadableStream': Invalid highWaterMark");
          size = strategy.size;
          if (size !== undefined && typeof size !== 'function') throw new TypeError("Failed to construct 'ReadableStream': The strategy's size is not a function");
        }
        start = method(source, 'start');
        pull = method(source, 'pull');
        cancel = method(source, 'cancel');
        by = native.incumbent();
        BRAND_PLATFORM(this, 'ReadableStream');
        s = { __proto__: null, self: this, state: 'readable', reader: null, disturbed: false, storedError: undefined, bytes: isByte, controller: undefined };
        RS_SLOT.put(this, s);
        if (isByte) {
          c = bytes().createController(s, source, pull, cancel, by, hwm, autoAllocate);
          s.controller = c;
          bytes().start(c, start);
          return;
        }
        c = RSC_SLOT.get(new ReadableStreamDefaultController(TOKEN, s));
        s.controller = c;
        c.hwm = hwm;
        c.source = source;
        c.pull = pull;
        c.cancel = cancel;
        c.size = size;
        c.t = by;
        PROMISE_THEN(PROMISE_RESOLVE(start ? native.callAs(by, start, source, c.self) : undefined), function () {
          c.started = true;
          callPullIfNeeded(c);
        }, function (e) { rcError(c, e); });
      }
      get locked() { return need(RS_SLOT, this).reader !== null; }
      getReader(options = undefined) {
        var s = need(RS_SLOT, this), mode = options === undefined || options === null ? undefined : options.mode;
        if (mode === undefined) return new ReadableStreamDefaultReader(this);
        mode = '' + mode;
        if (mode !== 'byob') throw new TypeError("Failed to execute 'getReader' on 'ReadableStream': Failed to read the 'mode' property from 'ReadableStreamGetReaderOptions': The provided value '" + mode + "' is not a valid enum value of type ReadableStreamReaderMode.");
        if (!s.bytes) throw new TypeError("Failed to execute 'getReader' on 'ReadableStream': Cannot use a BYOB reader with a non-byte stream");
        if (s.reader !== null) throw new TypeError("Failed to execute 'getReader' on 'ReadableStream': The stream is locked: another reader holds it");
        return bytes().newReader(s);
      }
      cancel(reason = undefined) {
        var s = RS_SLOT.get(this);
        if (s === undefined) return brandReject();
        if (s.reader !== null) return rsReject(new TypeError("Failed to execute 'cancel' on 'ReadableStream': Cannot cancel a stream that already has a reader"));
        return rsCancel(s, reason);
      }
    }
    tag(ReadableStream, 'ReadableStream');
    def(g, 'ReadableStream', ReadableStream);

    function brandReject() { return rsReject(new TypeError('Illegal invocation')); }

    // ---- Settled-state promises (a deferred with its state), for the ready and closed promises of a writer and the requests of a writable stream
    function dNew() {
      var d = { state: 'pending', promise: undefined, resolve: undefined, reject: undefined };
      d.promise = new SAFE_PROMISE(function (resolve, reject) { d.resolve = resolve; d.reject = reject; });
      return d;
    }
    function dResolve(d, v) { if (d.state === 'pending') { d.state = 'fulfilled'; d.resolve(v); } }
    function dReject(d, e) {
      if (d.state === 'pending') { d.state = 'rejected'; d.reject(e); }
    }
    // Rejects a promise that the page gets no chance to handle (a ready or closed promise of a writer), so it is not reported as unhandled.
    function dRejectHandled(d, e) {
      if (d.state === 'pending') { dReject(d, e); PROMISE_THEN(d.promise, undefined, noop); }
    }
    function pAll(list) {
      var count = list.length, d = dNew();
      if (count === 0) dResolve(d, undefined);
      list.forEach(function (p) {
        PROMISE_THEN(p, function () { count--; if (count === 0) dResolve(d, undefined); }, function (e) { dReject(d, e); });
      });
      return d.promise;
    }

    // ---- Queuing strategies
    var countSize = function size() { return 1; };
    var byteLengthSize = function size(chunk) { return chunk.byteLength; };
    function strategyInit(init, name) {
      if ((typeof init !== 'object' && typeof init !== 'function') || init === null) throw new TypeError("Failed to construct '" + name + "': The provided value is not of type 'QueuingStrategyInit'");
      if (init.highWaterMark === undefined) throw new TypeError("Failed to construct '" + name + "': Required member is undefined: highWaterMark");
      return Number(init.highWaterMark);
    }
    class CountQueuingStrategy {
      constructor(init) { COUNT_SLOT.put(this, { __proto__: null, hwm: strategyInit(init, 'CountQueuingStrategy') }); }
      get highWaterMark() { return need(COUNT_SLOT, this).hwm; }
      get size() { need(COUNT_SLOT, this); return countSize; }
    }
    tag(CountQueuingStrategy, 'CountQueuingStrategy');
    def(g, 'CountQueuingStrategy', CountQueuingStrategy);
    class ByteLengthQueuingStrategy {
      constructor(init) { LENGTH_SLOT.put(this, { __proto__: null, hwm: strategyInit(init, 'ByteLengthQueuingStrategy') }); }
      get highWaterMark() { return need(LENGTH_SLOT, this).hwm; }
      get size() { need(LENGTH_SLOT, this); return byteLengthSize; }
    }
    tag(ByteLengthQueuingStrategy, 'ByteLengthQueuingStrategy');
    def(g, 'ByteLengthQueuingStrategy', ByteLengthQueuingStrategy);
    // The high water mark and the size function of a strategy of a constructor.
    function strategyOf(strategy, defaultHwm, name) {
      var hwm = defaultHwm, size;
      if (strategy !== undefined && strategy !== null) {
        if (strategy.highWaterMark !== undefined) hwm = Number(strategy.highWaterMark);
        if (isNaN(hwm) || hwm < 0) throw new RangeError("Failed to construct '" + name + "': Invalid highWaterMark");
        size = strategy.size;
        if (size !== undefined && typeof size !== 'function') throw new TypeError("Failed to construct '" + name + "': The strategy's size is not a function");
      }
      return { hwm: hwm, size: size };
    }
    function sinkMethod(sink, name, who) {
      var f = sink[name];
      if (f !== undefined && typeof f !== 'function') throw new TypeError("Failed to construct '" + who + "': '" + name + "' must be a function");
      return f;
    }

    // ---- WritableStream: the stream, its default writer and its default controller
    var CLOSE = {};
    function wsCloseQueuedOrInFlight(s) { return s.closeRequest !== null || s.inFlightCloseRequest !== null; }
    function wsHasOperationInFlight(s) { return s.inFlightWriteRequest !== null || s.inFlightCloseRequest !== null; }
    function wcDesiredSize(c) { return c.hwm - c.queueTotalSize; }
    function wcBackpressure(c) { return wcDesiredSize(c) <= 0; }
    function wcDequeue(c) {
      var e = c.queue.shift();
      c.queueTotalSize -= e.size;
      if (c.queueTotalSize < 0) c.queueTotalSize = 0;
      return e.value;
    }
    function wcErrorIfNeeded(c, e) { if (c.stream.state === 'writable') wsStartErroring(c.stream, e); }
    function wcChunkSize(c, chunk) {
      if (!c.size) return 1;
      try { return Number(native.callAs(c.t, c.size, undefined, chunk)); } catch (e) { wcErrorIfNeeded(c, e); return 1; }
    }
    function wcAdvance(c) {
      var s = c.stream, head;
      if (!c.started || s.inFlightWriteRequest !== null) return;
      if (s.state === 'closed' || s.state === 'errored') return;
      if (s.state === 'erroring') { wsFinishErroring(s); return; }
      if (c.queue.length === 0) return;
      head = c.queue[0].value;
      if (head === CLOSE) wcProcessClose(c);
      else wcProcessWrite(c, head);
    }
    function sinkWrite(c, chunk) {
      try { return PROMISE_RESOLVE(c.write ? native.callAs(c.t, c.write, c.sink, chunk, c.self) : undefined); } catch (e) { return PROMISE_REJECT(e); }
    }
    function sinkClose(c) {
      try { return PROMISE_RESOLVE(c.close ? native.callAs(c.t, c.close, c.sink) : undefined); } catch (e) { return PROMISE_REJECT(e); }
    }
    function sinkAbort(c, reason) {
      try { return PROMISE_RESOLVE(c.abort ? native.callAs(c.t, c.abort, c.sink, reason) : undefined); } catch (e) { return PROMISE_REJECT(e); }
    }
    function wcProcessWrite(c, chunk) {
      var s = c.stream;
      s.inFlightWriteRequest = s.writeRequests.shift();
      PROMISE_THEN(sinkWrite(c, chunk), function () {
        var state = s.state;
        dResolve(s.inFlightWriteRequest, undefined);
        s.inFlightWriteRequest = null;
        wcDequeue(c);
        if (!wsCloseQueuedOrInFlight(s) && state === 'writable') wsUpdateBackpressure(s, wcBackpressure(c));
        wcAdvance(c);
      }, function (e) {
        dReject(s.inFlightWriteRequest, e);
        s.inFlightWriteRequest = null;
        wsDealWithRejection(s, e);
      });
    }
    function wcProcessClose(c) {
      var s = c.stream;
      s.inFlightCloseRequest = s.closeRequest;
      s.closeRequest = null;
      wcDequeue(c);
      PROMISE_THEN(sinkClose(c), function () {
        dResolve(s.inFlightCloseRequest, undefined);
        s.inFlightCloseRequest = null;
        if (s.state === 'erroring') {
          s.storedError = undefined;
          if (s.pendingAbortRequest !== null) { dResolve(s.pendingAbortRequest.d, undefined); s.pendingAbortRequest = null; }
        }
        s.state = 'closed';
        if (s.writer) dResolve(s.writer.closed, undefined);
      }, function (e) {
        dReject(s.inFlightCloseRequest, e);
        s.inFlightCloseRequest = null;
        if (s.pendingAbortRequest !== null) { dReject(s.pendingAbortRequest.d, e); s.pendingAbortRequest = null; }
        wsDealWithRejection(s, e);
      });
    }
    function wcWrite(c, chunk, size) {
      var s = c.stream;
      try {
        if (!(size >= 0) || size === Infinity) throw new RangeError('The size a queuing strategy gives a chunk has to be a finite number of 0 or more');
        c.queue.push({ value: chunk, size: size });
        c.queueTotalSize += size;
      } catch (e) { wcErrorIfNeeded(c, e); return; }
      if (!wsCloseQueuedOrInFlight(s) && s.state === 'writable') wsUpdateBackpressure(s, wcBackpressure(c));
      wcAdvance(c);
    }
    function rejectedD(e) { var d = dNew(); dRejectHandled(d, e); return d; }
    function wrEnsureRejected(w, field, e) {
      var d = w[field];
      if (d.state === 'pending') dRejectHandled(d, e);
      else w[field] = rejectedD(e);
    }
    function wsRejectCloseAndClosed(s) {
      if (s.closeRequest !== null) { dReject(s.closeRequest, s.storedError); s.closeRequest = null; }
      if (s.writer) wrEnsureRejected(s.writer, 'closed', s.storedError);
    }
    function wsStartErroring(s, reason) {
      s.state = 'erroring';
      s.storedError = reason;
      if (s.writer) wrEnsureRejected(s.writer, 'ready', reason);
      if (!wsHasOperationInFlight(s) && s.controller.started) wsFinishErroring(s);
    }
    function wsFinishErroring(s) {
      var c = s.controller, e = s.storedError, req;
      s.state = 'errored';
      c.queue = [];
      c.queueTotalSize = 0;
      s.writeRequests.forEach(function (r) { dReject(r, e); });
      s.writeRequests = [];
      req = s.pendingAbortRequest;
      if (req === null) { wsRejectCloseAndClosed(s); return; }
      s.pendingAbortRequest = null;
      if (req.wasAlreadyErroring) { dReject(req.d, e); wsRejectCloseAndClosed(s); return; }
      PROMISE_THEN(sinkAbort(c, req.reason), function () {
        dResolve(req.d, undefined);
        wsRejectCloseAndClosed(s);
      }, function (err) {
        dReject(req.d, err);
        wsRejectCloseAndClosed(s);
      });
    }
    function wsDealWithRejection(s, e) {
      if (s.state === 'writable') wsStartErroring(s, e);
      else if (s.state === 'erroring') wsFinishErroring(s);
    }
    function wsUpdateBackpressure(s, bp) {
      var w = s.writer;
      if (w && bp !== s.backpressure) {
        if (bp) w.ready = dNew();
        else dResolve(w.ready, undefined);
      }
      s.backpressure = bp;
    }
    function wsAbort(s, reason) {
      var state = s.state, wasAlreadyErroring = false, d;
      if (state === 'closed' || state === 'errored') return PROMISE_RESOLVE(undefined);
      abort(controllerOf(s.controller.abortController).signal, reason);
      state = s.state;
      if (state === 'closed' || state === 'errored') return PROMISE_RESOLVE(undefined);
      if (s.pendingAbortRequest !== null) return s.pendingAbortRequest.d.promise;
      if (state === 'erroring') { wasAlreadyErroring = true; reason = undefined; }
      d = dNew();
      s.pendingAbortRequest = { d: d, reason: reason, wasAlreadyErroring: wasAlreadyErroring };
      if (!wasAlreadyErroring) wsStartErroring(s, reason);
      return d.promise;
    }
    function wsClose(s) {
      var state = s.state, d, w = s.writer;
      if (state === 'closed' || state === 'errored') return rsReject(new TypeError('Failed to execute \'close\' on \'WritableStream\': The stream is not in a state that permits close'));
      d = dNew();
      s.closeRequest = d;
      if (w && s.backpressure && state === 'writable') dResolve(w.ready, undefined);
      s.controller.queue.push({ value: CLOSE, size: 0 });
      wcAdvance(s.controller);
      return d.promise;
    }
    function wrWrite(w, chunk) {
      var s = w.stream, c, size, state, d;
      if (!s) return rsReject(new TypeError('Failed to execute \'write\' on \'WritableStreamDefaultWriter\': This writer has released its stream, and cannot write to it'));
      c = s.controller;
      size = wcChunkSize(c, chunk);
      if (s !== w.stream) return rsReject(new TypeError('Failed to execute \'write\' on \'WritableStreamDefaultWriter\': This writer has released its stream, and cannot write to it'));
      state = s.state;
      if (state === 'errored') return rsReject(s.storedError);
      if (wsCloseQueuedOrInFlight(s) || state === 'closed') return rsReject(new TypeError('Failed to write to a writable stream: The stream is closing or closed'));
      if (state === 'erroring') return rsReject(s.storedError);
      d = dNew();
      s.writeRequests.push(d);
      wcWrite(c, chunk, size);
      return d.promise;
    }
    function wrRelease(w) {
      var s = w.stream, e;
      if (!s) return;
      e = new TypeError('This writer has released its stream, and no longer learns what becomes of it');
      wrEnsureRejected(w, 'ready', e);
      wrEnsureRejected(w, 'closed', e);
      s.writer = null;
      w.stream = null;
    }
    function wrDesiredSize(w) {
      var s = w.stream;
      if (!s) throw new TypeError('Failed to execute \'desiredSize\' on \'WritableStreamDefaultWriter\': This writer has released its stream, and no longer learns what becomes of it');
      if (s.state === 'errored' || s.state === 'erroring') return null;
      if (s.state === 'closed') return 0;
      return wcDesiredSize(s.controller);
    }

    class WritableStreamDefaultController {
      constructor(token = undefined, stream) {
        if (token !== TOKEN) throw new TypeError('Illegal constructor');
        WSC_SLOT.put(this, { __proto__: null, self: this, stream: stream, queue: [], queueTotalSize: 0, started: false, hwm: 1,
          abortController: new AbortController(), sink: undefined, write: undefined, close: undefined, abort: undefined, size: undefined, t: undefined });
        BRAND_PLATFORM(this, 'WritableStreamDefaultController');
      }
      get signal() { return controllerOf(need(WSC_SLOT, this).abortController).signal; }
      error(e = undefined) {
        var c = need(WSC_SLOT, this);
        if (c.stream.state === 'writable') wsStartErroring(c.stream, e);
      }
    }
    tag(WritableStreamDefaultController, 'WritableStreamDefaultController');
    def(g, 'WritableStreamDefaultController', WritableStreamDefaultController);

    class WritableStreamDefaultWriter {
      constructor(stream) {
        var s = WS_SLOT.get(stream), w, state;
        if (s === undefined) throw new TypeError("Failed to construct 'WritableStreamDefaultWriter': parameter 1 is not of type 'WritableStream'");
        if (s.writer !== null) throw new TypeError("Failed to construct 'WritableStreamDefaultWriter': The stream is locked: another writer holds it");
        w = { __proto__: null, self: this, stream: s, ready: undefined, closed: undefined };
        WSW_SLOT.put(this, w);
        BRAND_PLATFORM(this, 'WritableStreamDefaultWriter');
        s.writer = w;
        state = s.state;
        if (state === 'writable') {
          w.ready = dNew();
          if (wsCloseQueuedOrInFlight(s) || !s.backpressure) dResolve(w.ready, undefined);
          w.closed = dNew();
        } else if (state === 'erroring') {
          w.ready = rejectedD(s.storedError);
          w.closed = dNew();
        } else if (state === 'closed') {
          w.ready = dNew();
          dResolve(w.ready, undefined);
          w.closed = dNew();
          dResolve(w.closed, undefined);
        } else {
          w.ready = rejectedD(s.storedError);
          w.closed = rejectedD(s.storedError);
        }
      }
      get closed() {
        var w = WSW_SLOT.get(this);
        return w === undefined ? brandReject() : w.closed.promise;
      }
      get ready() {
        var w = WSW_SLOT.get(this);
        return w === undefined ? brandReject() : w.ready.promise;
      }
      get desiredSize() { return wrDesiredSize(need(WSW_SLOT, this)); }
      abort(reason = undefined) {
        var w = WSW_SLOT.get(this);
        if (w === undefined) return brandReject();
        if (!w.stream) return rsReject(new TypeError('Failed to execute \'abort\' on \'WritableStreamDefaultWriter\': This writer has released its stream, and cannot abort it'));
        return wsAbort(w.stream, reason);
      }
      close() {
        var w = WSW_SLOT.get(this), s;
        if (w === undefined) return brandReject();
        s = w.stream;
        if (!s) return rsReject(new TypeError('Failed to execute \'close\' on \'WritableStreamDefaultWriter\': This writer has released its stream, and cannot close it'));
        if (wsCloseQueuedOrInFlight(s)) return rsReject(new TypeError('Failed to execute \'close\' on \'WritableStreamDefaultWriter\': Cannot close a closing or closed stream'));
        return wsClose(s);
      }
      releaseLock() { wrRelease(need(WSW_SLOT, this)); }
      write(chunk = undefined) {
        var w = WSW_SLOT.get(this);
        return w === undefined ? brandReject() : wrWrite(w, chunk);
      }
    }
    tag(WritableStreamDefaultWriter, 'WritableStreamDefaultWriter');
    def(g, 'WritableStreamDefaultWriter', WritableStreamDefaultWriter);

    class WritableStream {
      constructor(underlyingSink = undefined, strategy) {
        var sink = underlyingSink === undefined || underlyingSink === null ? {} : underlyingSink, c, start, st, by, s;
        if (typeof sink !== 'object' && typeof sink !== 'function') throw new TypeError("Failed to construct 'WritableStream': The underlying sink is not an object");
        if (sink.type !== undefined) throw new RangeError("Failed to construct 'WritableStream': Invalid type is specified");
        st = strategyOf(strategy, 1, 'WritableStream');
        start = sinkMethod(sink, 'start', 'WritableStream');
        by = native.incumbent();
        BRAND_PLATFORM(this, 'WritableStream');
        s = { __proto__: null, self: this, state: 'writable', storedError: undefined, writer: null, writeRequests: [], inFlightWriteRequest: null,
          closeRequest: null, inFlightCloseRequest: null, pendingAbortRequest: null, backpressure: false, controller: undefined };
        WS_SLOT.put(this, s);
        c = WSC_SLOT.get(new WritableStreamDefaultController(TOKEN, s));
        s.controller = c;
        c.hwm = st.hwm;
        c.sink = sink;
        c.write = sinkMethod(sink, 'write', 'WritableStream');
        c.close = sinkMethod(sink, 'close', 'WritableStream');
        c.abort = sinkMethod(sink, 'abort', 'WritableStream');
        c.size = st.size;
        c.t = by;
        s.backpressure = wcBackpressure(c);
        PROMISE_THEN(PROMISE_RESOLVE(start ? native.callAs(by, start, sink, c.self) : undefined), function () {
          c.started = true;
          wcAdvance(c);
        }, function (e) {
          c.started = true;
          wsDealWithRejection(s, e);
        });
      }
      get locked() { return need(WS_SLOT, this).writer !== null; }
      abort(reason = undefined) {
        var s = WS_SLOT.get(this);
        if (s === undefined) return brandReject();
        if (s.writer !== null) return rsReject(new TypeError("Failed to execute 'abort' on 'WritableStream': Cannot abort a locked stream"));
        return wsAbort(s, reason);
      }
      close() {
        var s = WS_SLOT.get(this);
        if (s === undefined) return brandReject();
        if (s.writer !== null) return rsReject(new TypeError("Failed to execute 'close' on 'WritableStream': Cannot close a locked stream"));
        if (wsCloseQueuedOrInFlight(s)) return rsReject(new TypeError("Failed to execute 'close' on 'WritableStream': Cannot close a closing or closed stream"));
        return wsClose(s);
      }
      getWriter() { need(WS_SLOT, this); return new WritableStreamDefaultWriter(this); }
    }
    tag(WritableStream, 'WritableStream');
    def(g, 'WritableStream', WritableStream);

    // ---- TransformStream and its default controller
    function tsSetBackpressure(s, bp) {
      if (s.bpChange) dResolve(s.bpChange, undefined);
      s.bpChange = dNew();
      s.backpressure = bp;
    }
    function tsUnblockWrite(s) { if (s.backpressure) tsSetBackpressure(s, false); }
    function tsErrorWritable(s, e) {
      wcErrorIfNeeded(s.writable.controller, e);
      tsUnblockWrite(s);
    }
    function tsError(s, e) {
      rcError(s.rc, e);
      tsErrorWritable(s, e);
    }
    function tsEnqueue(c, chunk) {
      var s = c.stream, rc = s.rc;
      if (!rcCanCloseOrEnqueue(rc)) throw new TypeError('Failed to execute \'enqueue\' on \'TransformStreamDefaultController\': The readable side is not in a state that permits enqueue');
      try { rcEnqueue(rc, chunk); } catch (e) {
        tsErrorWritable(s, e);
        throw s.readable.storedError;
      }
      if (!shouldCallPull(rc) !== s.backpressure) tsSetBackpressure(s, true);
    }
    function tsPerformTransform(c, chunk) {
      var s = c.stream, p;
      try {
        if (c.transform) p = PROMISE_RESOLVE(native.callAs(c.t, c.transform, c.transformer, chunk, c.self));
        else { tsEnqueue(c, chunk); p = PROMISE_RESOLVE(undefined); }
      } catch (e) { p = PROMISE_REJECT(e); }
      return PROMISE_THEN(p, undefined, function (e) { tsError(s, e); throw e; });
    }
    function tsSinkWrite(s, chunk) {
      var c = s.controller;
      if (s.backpressure) {
        return PROMISE_THEN(s.bpChange.promise, function () {
          if (s.writable.state === 'erroring') throw s.writable.storedError;
          return tsPerformTransform(c, chunk);
        });
      }
      return tsPerformTransform(c, chunk);
    }
    function tsCallAlgorithm(c, f, arg) {
      try { return PROMISE_RESOLVE(f ? native.callAs(c.t, f, c.transformer, arg) : undefined); } catch (e) { return PROMISE_REJECT(e); }
    }
    function tsSinkClose(s) {
      var c = s.controller, rs = s.readable, d;
      if (c.finish) return c.finish.promise;
      d = c.finish = dNew();
      PROMISE_THEN(tsCallAlgorithm(c, c.flush, c.self), function () {
        if (rs.state === 'errored') dReject(d, rs.storedError);
        else { rcClose(s.rc); dResolve(d, undefined); }
      }, function (e) {
        rcError(s.rc, e);
        dReject(d, e);
      });
      return d.promise;
    }
    function tsSinkAbort(s, reason) {
      var c = s.controller, rs = s.readable, d;
      if (c.finish) return c.finish.promise;
      d = c.finish = dNew();
      PROMISE_THEN(tsCallAlgorithm(c, c.cancel, reason), function () {
        if (rs.state === 'errored') dReject(d, rs.storedError);
        else { rcError(s.rc, reason); dResolve(d, undefined); }
      }, function (e) {
        rcError(s.rc, e);
        dReject(d, e);
      });
      return d.promise;
    }
    function tsSourceCancel(s, reason) {
      var c = s.controller, ws = s.writable, d;
      if (c.finish) return c.finish.promise;
      d = c.finish = dNew();
      PROMISE_THEN(tsCallAlgorithm(c, c.cancel, reason), function () {
        if (ws.state === 'errored') dReject(d, ws.storedError);
        else { wcErrorIfNeeded(ws.controller, reason); tsUnblockWrite(s); dResolve(d, undefined); }
      }, function (e) {
        wcErrorIfNeeded(ws.controller, e);
        tsUnblockWrite(s);
        dReject(d, e);
      });
      return d.promise;
    }

    // tsEnqueue for the controller object that the callbacks of a transformer are given.
    function tsEnqueueInto(controller, chunk) { tsEnqueue(TSC_SLOT.get(controller), chunk); }

    class TransformStreamDefaultController {
      constructor(token = undefined, stream) {
        if (token !== TOKEN) throw new TypeError('Illegal constructor');
        BRAND_PLATFORM(this, 'TransformStreamDefaultController');
        TSC_SLOT.put(this, { __proto__: null, self: this, stream: stream, transformer: undefined, t: undefined, transform: undefined,
          flush: undefined, cancel: undefined, finish: null });
      }
      get desiredSize() { return desiredSize(need(TSC_SLOT, this).stream.rc); }
      enqueue(chunk = undefined) { tsEnqueue(need(TSC_SLOT, this), chunk); }
      error(e = undefined) { tsError(need(TSC_SLOT, this).stream, e); }
      terminate() {
        var s = need(TSC_SLOT, this).stream;
        rcClose(s.rc);
        tsErrorWritable(s, new TypeError('TransformStream terminated'));
      }
    }
    tag(TransformStreamDefaultController, 'TransformStreamDefaultController');
    def(g, 'TransformStreamDefaultController', TransformStreamDefaultController);

    class TransformStream {
      constructor(transformer = undefined, writableStrategy, readableStrategy) {
        var obj = transformer === undefined || transformer === null ? {} : transformer, by, c, start, ws, rs, s, startD = dNew();
        if (typeof obj !== 'object' && typeof obj !== 'function') throw new TypeError("Failed to construct 'TransformStream': The transformer is not an object");
        if (obj.readableType !== undefined) throw new RangeError("Failed to construct 'TransformStream': Invalid readable type specified");
        if (obj.writableType !== undefined) throw new RangeError("Failed to construct 'TransformStream': Invalid writable type specified");
        start = sinkMethod(obj, 'start', 'TransformStream');
        ws = strategyOf(writableStrategy, 1, 'TransformStream');
        rs = strategyOf(readableStrategy, 0, 'TransformStream');
        by = native.incumbent();
        BRAND_PLATFORM(this, 'TransformStream');
        s = { __proto__: null, self: this, controller: undefined, backpressure: undefined, bpChange: null, rc: undefined, writable: undefined,
          readable: undefined };
        TS_SLOT.put(this, s);
        c = TSC_SLOT.get(new TransformStreamDefaultController(TOKEN, s));
        c.transformer = obj;
        c.t = by;
        c.transform = sinkMethod(obj, 'transform', 'TransformStream');
        c.flush = sinkMethod(obj, 'flush', 'TransformStream');
        c.cancel = sinkMethod(obj, 'cancel', 'TransformStream');
        s.controller = c;
        s.writable = WS_SLOT.get(new WritableStream({
          __proto__: null,
          start: function () { return startD.promise; },
          write: function (chunk) { return tsSinkWrite(s, chunk); },
          close: function () { return tsSinkClose(s); },
          abort: function (reason) { return tsSinkAbort(s, reason); }
        }, { __proto__: null, highWaterMark: ws.hwm, size: ws.size }));
        s.readable = RS_SLOT.get(new ReadableStream({
          __proto__: null,
          start: function (controller) { s.rc = RSC_SLOT.get(controller); return startD.promise; },
          pull: function () { tsSetBackpressure(s, false); return s.bpChange.promise; },
          cancel: function (reason) { return tsSourceCancel(s, reason); }
        }, { __proto__: null, highWaterMark: rs.hwm, size: rs.size }));
        tsSetBackpressure(s, true);
        dResolve(startD, start ? native.callAs(by, start, obj, c.self) : undefined);
      }
      get readable() { return need(TS_SLOT, this).readable.self; }
      get writable() { return need(TS_SLOT, this).writable.self; }
    }
    tag(TransformStream, 'TransformStream');
    def(g, 'TransformStream', TransformStream);

    // ---- Piping
    function pipeOptions(options, who) {
      var o = { close: false, abort: false, cancel: false, signal: undefined };
      if (options === undefined || options === null) return o;
      if (typeof options !== 'object' && typeof options !== 'function') throw new TypeError("Failed to execute '" + who + "' on 'ReadableStream': The provided value is not of type 'StreamPipeOptions'");
      o.abort = !!options.preventAbort;
      o.cancel = !!options.preventCancel;
      o.close = !!options.preventClose;
      o.signal = options.signal;
      if (o.signal !== undefined && !IS_SIGNAL(o.signal)) throw new TypeError("Failed to execute '" + who + "' on 'ReadableStream': Failed to read the 'signal' property from 'StreamPipeOptions': Failed to convert value to 'AbortSignal'.");
      return o;
    }
    // source and dest are the records of the streams.
    function rsPipe(source, dest, o) {
      var reader = RSR_SLOT.get(new ReadableStreamDefaultReader(source.self)), writer = WSW_SLOT.get(new WritableStreamDefaultWriter(dest.self)),
          d = dNew(), shuttingDown = false,
          currentWrite = PROMISE_RESOLVE(undefined), signal = o.signal, onAbort, rclosed = reader.closedPromise, wclosed = writer.closed.promise;
      source.disturbed = true;
      function finalize(isError, error) {
        wrRelease(writer);
        rsReleaseReader(reader);
        if (signal) EVENT_TARGET_REMOVE(signal, 'abort', onAbort);
        if (isError) dReject(d, error);
        else dResolve(d, undefined);
      }
      function waitWrites() {
        var cw = currentWrite;
        return PROMISE_THEN(cw, function () { return cw !== currentWrite ? waitWrites() : undefined; });
      }
      function shutdown(isError, error) {
        if (shuttingDown) return;
        shuttingDown = true;
        if (dest.state === 'writable' && !wsCloseQueuedOrInFlight(dest)) PROMISE_THEN(waitWrites(), function () { finalize(isError, error); });
        else finalize(isError, error);
      }
      function shutdownWithAction(action, isError, error) {
        if (shuttingDown) return;
        shuttingDown = true;
        function rest() {
          var p;
          try { p = PROMISE_RESOLVE(action()); } catch (e) { p = PROMISE_REJECT(e); }
          PROMISE_THEN(p, function () { finalize(isError, error); }, function (e) { finalize(true, e); });
        }
        if (dest.state === 'writable' && !wsCloseQueuedOrInFlight(dest)) PROMISE_THEN(waitWrites(), rest);
        else rest();
      }
      function sourceErrored(e) {
        if (!o.abort) shutdownWithAction(function () { return wsAbort(dest, e); }, true, e);
        else shutdown(true, e);
      }
      function destErrored(e) {
        if (!o.cancel) shutdownWithAction(function () { return rsCancel(source, e); }, true, e);
        else shutdown(true, e);
      }
      function sourceClosed() {
        if (!o.close) {
          shutdownWithAction(function () {
            var state = dest.state;
            if (wsCloseQueuedOrInFlight(dest) || state === 'closed') return PROMISE_RESOLVE(undefined);
            if (state === 'errored') return rsReject(dest.storedError);
            return wsClose(dest);
          });
        } else shutdown(false);
      }
      function loop() {
        if (shuttingDown) return;
        PROMISE_THEN(writer.ready.promise, function () {
          if (shuttingDown) return;
          rsReadWith(reader, function (r) {
            if (r.done) return;
            currentWrite = PROMISE_THEN(wrWrite(writer, r.value), undefined, noop);
            loop();
          }, noop);
        }, noop);
      }
      if (signal) {
        onAbort = function () {
          var e = signal.reason;
          shutdownWithAction(function () {
            var actions = [];
            if (!o.abort) actions.push(dest.state === 'writable' ? wsAbort(dest, e) : PROMISE_RESOLVE(undefined));
            if (!o.cancel) actions.push(source.state === 'readable' ? rsCancel(source, e) : PROMISE_RESOLVE(undefined));
            return pAll(actions);
          }, true, e);
        };
        if (signal.aborted) { onAbort(); return d.promise; }
        EVENT_TARGET_ADD(signal, 'abort', onAbort);
      }
      if (source.state === 'errored') sourceErrored(source.storedError);
      else PROMISE_THEN(rclosed, undefined, function (e) { if (!shuttingDown) sourceErrored(e); });
      if (dest.state === 'errored') destErrored(dest.storedError);
      else PROMISE_THEN(wclosed, undefined, function (e) { if (!shuttingDown) destErrored(e); });
      if (source.state === 'closed') sourceClosed();
      else PROMISE_THEN(rclosed, function () { if (!shuttingDown) sourceClosed(); }, noop);
      if (wsCloseQueuedOrInFlight(dest) || dest.state === 'closed') {
        var closing = new TypeError('the destination was closed while data was still to be piped into it');
        destErrored(closing);
      }
      if (!shuttingDown) loop();
      return d.promise;
    }
    def(ReadableStream.prototype, 'pipeTo', function pipeTo(destination, options = undefined) {
      var source, dest, o;
      try {
        source = need(RS_SLOT, this);
        dest = WS_SLOT.get(destination);
        if (dest === undefined) throw new TypeError("Failed to execute 'pipeTo' on 'ReadableStream': Parameter 1 is not of type 'WritableStream'.");
        o = pipeOptions(options, 'pipeTo');
        if (source.reader !== null) throw new TypeError("Failed to execute 'pipeTo' on 'ReadableStream': Cannot pipe a locked stream");
        if (dest.writer !== null) throw new TypeError("Failed to execute 'pipeTo' on 'ReadableStream': Cannot pipe to a locked stream");
      } catch (e) { return rsReject(e); }
      return rsPipe(source, dest, o);
    });
    def(ReadableStream.prototype, 'pipeThrough', function pipeThrough(transform, options = undefined) {
      var source = need(RS_SLOT, this), readable, writable, dest, o;
      if (transform === undefined || transform === null || (typeof transform !== 'object' && typeof transform !== 'function')) throw new TypeError("Failed to execute 'pipeThrough' on 'ReadableStream': The provided value is not of type 'ReadableWritablePair'");
      readable = transform.readable;
      writable = transform.writable;
      if (RS_SLOT.get(readable) === undefined) throw new TypeError("Failed to execute 'pipeThrough' on 'ReadableStream': Failed to read the 'readable' property from 'ReadableWritablePair': Failed to convert value to 'ReadableStream'.");
      dest = WS_SLOT.get(writable);
      if (dest === undefined) throw new TypeError("Failed to execute 'pipeThrough' on 'ReadableStream': Failed to read the 'writable' property from 'ReadableWritablePair': Failed to convert value to 'WritableStream'.");
      o = pipeOptions(options, 'pipeThrough');
      if (source.reader !== null) throw new TypeError("Failed to execute 'pipeThrough' on 'ReadableStream': Cannot pipe a locked stream");
      if (dest.writer !== null) throw new TypeError("Failed to execute 'pipeThrough' on 'ReadableStream': Cannot pipe to a locked stream");
      PROMISE_THEN(rsPipe(source, dest, o), undefined, noop);
      return readable;
    });

    // ---- tee and async iteration
    function lockedTypeError(who) {
      return new TypeError("Failed to execute '" + who + "' on 'ReadableStream': The stream is locked to a reader, and only one that is not locked can be read this way");
    }
    // Two branches that each get every chunk of the stream (the same objects); the stream is cancelled, with both reasons, when both are.
    function rsTee(stream) {
      if (stream.bytes) return bytes().tee(stream);
      var reader = RSR_SLOT.get(new ReadableStreamDefaultReader(stream.self)), reading = false, readAgain = false, canceled = [false, false],
          reasons = [undefined, undefined], cancelD = dNew(), branches = [], rcs = [];
      function settleCancel() { if (!canceled[0] || !canceled[1]) dResolve(cancelD, undefined); }
      function pull() {
        if (reading) { readAgain = true; return PROMISE_RESOLVE(undefined); }
        reading = true;
        rsReadWith(reader, function (r) {
          if (r.done) {
            reading = false;
            if (!canceled[0]) rcClose(rcs[0]);
            if (!canceled[1]) rcClose(rcs[1]);
            settleCancel();
            return;
          }
          PROMISE_THEN(PROMISE_RESOLVE(undefined), function () {
            var i;
            readAgain = false;
            for (i = 0; i < 2; i++) if (!canceled[i] && rcCanCloseOrEnqueue(rcs[i])) rcEnqueue(rcs[i], r.value);
            reading = false;
            if (readAgain) pull();
          });
        }, function () { reading = false; });
        return PROMISE_RESOLVE(undefined);
      }
      function branch(i) {
        branches[i] = new ReadableStream({
          __proto__: null,
          pull: pull,
          cancel: function (reason) {
            canceled[i] = true;
            reasons[i] = reason;
            if (canceled[1 - i]) dResolve(cancelD, rsCancel(stream, [reasons[0], reasons[1]]));
            return cancelD.promise;
          }
        });
        rcs[i] = RS_SLOT.get(branches[i]).controller;
      }
      branch(0);
      branch(1);
      PROMISE_THEN(reader.closedPromise, undefined, function (e) {
        rcError(rcs[0], e);
        rcError(rcs[1], e);
        settleCancel();
      });
      return [branches[0], branches[1]];
    }
    def(ReadableStream.prototype, 'tee', function tee() {
      var s = need(RS_SLOT, this);
      if (s.reader !== null) throw lockedTypeError('tee');
      return rsTee(s);
    });

    // ---- The body of a Response made of a stream: net.js reads it through native.shared.streamBody
    var TA_LENGTH = UNCURRY(Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Uint8Array.prototype), 'length').get),
        TA_SET = UNCURRY(Uint8Array.prototype.set);
    // Reads every chunk of a stream (each a Uint8Array) and joins them into one new Uint8Array; a chunk of another kind errors the stream, and
    // a stream that is errored refuses with what it was errored with.
    function rsReadAllBytes(stream) {
      var reader, record, d = dNew(), chunks = [], total = 0, sync = false, more = false;
      try {
        reader = RSR_SLOT.get(new ReadableStreamDefaultReader(stream));
        record = reader.stream;
      } catch (x) {
        dReject(d, x);
        return d.promise;
      }
      function step() {
        do {
          more = false;
          sync = true;
          rsReadWith(reader, onRead, onError);
          sync = false;
        } while (more);
      }
      function onRead(r) {
        var out, i, at, e;
        if (r.done) {
          try {
            out = new SAFE_UINT8(total);
            at = 0;
            for (i = 0; i < chunks.length; i++) {
              TA_SET(out, chunks[i], at);
              at += TA_LENGTH(chunks[i]);
            }
          } catch (x) {
            dReject(d, new TypeError('Failed to fetch'));
            return;
          }
          dResolve(d, out);
          return;
        }
        try {
          if (OBJECT_TO_STRING(r.value) !== '[object Uint8Array]') throw 0;
          total += TA_LENGTH(r.value);
        } catch (x) {
          e = new TypeError('Failed to fetch');
          PROMISE_THEN(rsCancel(record, e), undefined, noop);
          dReject(d, e);
          return;
        }
        chunks[chunks.length] = r.value;
        if (sync) more = true;
        else step();
      }
      function onError(e) { dReject(d, e); }
      step();
      return d.promise;
    }
    // What net.js does with a body that is a stream.  A stream is known by its record, so that an object that only looks like
    // one is not taken for one.
    native.shared.streamBody = {
      __proto__: null,
      is: function (v) { return RS_SLOT.get(v) !== undefined; },
      unusable: function (v) { var s = RS_SLOT.get(v); return s.reader !== null || s.disturbed; },
      disturbed: function (v) { return RS_SLOT.get(v).disturbed; },
      disturb: function (v) { RS_SLOT.get(v).disturbed = true; },
      // Errors a stream that can still be read.
      error: function (v, e) {
        var s = RS_SLOT.get(v);
        if (s.state !== 'readable') return;
        if (s.bytes) bytes().error(s.controller, e);
        else rcError(s.controller, e);
      },
      readAll: rsReadAllBytes,
      tee: function (v) { return rsTee(RS_SLOT.get(v)); }
    };
    // The async iterator of a stream, as Web IDL makes one: its state is { reader, preventCancel, ongoing (the promise of the last
    // next() not yet settled, or null), finished }.
    var ITERATORS = new SAFE_WEAK_MAP();
    var ITERATOR_PROTOTYPE = OBJECT_CREATE(REFLECT_GET_PROTOTYPE_OF(REFLECT_GET_PROTOTYPE_OF((async function* () { }).prototype)));
    function iterResult(value, done) { return { value: value, done: done }; }
    function iterNextSteps(st) {
      if (st.finished) return PROMISE_RESOLVE(iterResult(undefined, true));
      return new SAFE_PROMISE(function (resolve, reject) {
        rsReadWith(st.reader, function (r) {
          st.ongoing = null;
          if (!r.done) { resolve(iterResult(r.value, false)); return; }
          st.finished = true;
          rsReleaseReader(st.reader);
          resolve(iterResult(undefined, true));
        }, function (e) {
          st.ongoing = null;
          st.finished = true;
          rsReleaseReader(st.reader);
          reject(e);
        });
      });
    }
    function iterReturnSteps(st, value) {
      var reader = st.reader, result;
      if (st.finished) return PROMISE_RESOLVE(undefined);
      st.finished = true;
      result = st.preventCancel ? PROMISE_RESOLVE(undefined) : rsCancel(reader.stream, value);
      rsReleaseReader(reader);
      return result;
    }
    OBJECT_DEFINE_PROPERTY(ITERATOR_PROTOTYPE, 'next', { __proto__: null, writable: true, enumerable: true, configurable: true, value: function next() {
      var st = WEAK_MAP_GET(ITERATORS, this), p;
      if (!st) return rsReject(new TypeError("Failed to execute 'next' on 'AsyncIterator_ReadableStream': Illegal invocation"));
      function steps() { return iterNextSteps(st); }
      p = st.ongoing ? PROMISE_THEN(st.ongoing, steps, steps) : steps();
      st.ongoing = p;
      return p;
    } });
    OBJECT_DEFINE_PROPERTY(ITERATOR_PROTOTYPE, 'return', { __proto__: null, writable: true, enumerable: true, configurable: true, value: ({ return() {
      var st = WEAK_MAP_GET(ITERATORS, this), value = arguments[0], p;
      if (!st) return rsReject(new TypeError("Failed to execute 'return' on 'AsyncIterator_ReadableStream': Illegal invocation"));
      function steps() { return iterReturnSteps(st, value); }
      p = st.ongoing ? PROMISE_THEN(st.ongoing, steps, steps) : steps();
      return PROMISE_THEN(p, function () { return iterResult(value, true); });
    } }).return });
    OBJECT_DEFINE_PROPERTY(ITERATOR_PROTOTYPE, SYMBOL_TO_STRING_TAG, { __proto__: null, value: 'ReadableStream AsyncIterator', configurable: true });
    ReadableStream.prototype.values = function values() {
      var s = need(RS_SLOT, this), options = arguments[0], preventCancel = false, it;
      if (options !== undefined && options !== null) {
        if (typeof options !== 'object' && typeof options !== 'function') throw new TypeError("Failed to execute 'values' on 'ReadableStream': The provided value is not of type 'ReadableStreamIteratorOptions'.");
        preventCancel = !!options.preventCancel;
      }
      if (s.reader !== null) throw lockedTypeError('values');
      it = OBJECT_CREATE(ITERATOR_PROTOTYPE);
      WEAK_MAP_SET(ITERATORS, it, { reader: RSR_SLOT.get(new ReadableStreamDefaultReader(this)), preventCancel: preventCancel, ongoing: null, finished: false });
      return it;
    };
    def(ReadableStream.prototype, Symbol.asyncIterator, ReadableStream.prototype.values);

    // ---- The checks of a chunk of bytes, as they are before a page's scripts run
    var IS_VIEW = ArrayBuffer.isView,
        AB_BYTE_LENGTH = UNCURRY(Object.getOwnPropertyDescriptor(ArrayBuffer.prototype, 'byteLength').get),
        TA_BUFFER = UNCURRY(Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Uint8Array.prototype), 'buffer').get),
        DV_BUFFER = UNCURRY(Object.getOwnPropertyDescriptor(DataView.prototype, 'buffer').get),
        OBJECT_TO_STRING = UNCURRY(Object.prototype.toString),
        SAFE_UINT8 = Uint8Array;
    // Whether a value is an ArrayBuffer (of any realm, not a SharedArrayBuffer) or a view on one.
    function isBytes(chunk) {
      var buffer = chunk;
      try {
        if (IS_VIEW(chunk)) {
          try { buffer = TA_BUFFER(chunk); } catch (e) { buffer = DV_BUFFER(chunk); }
        }
        AB_BYTE_LENGTH(buffer);
        return true;
      } catch (e) { return false; }
    }

    // ---- What the script group "streams-bytes" uses of this part and of the built-ins (taken before a page's scripts)
    var SAFE_ARRAY_BUFFER = ArrayBuffer,
        TYPED_PROTOTYPE = Object.getPrototypeOf(Uint8Array.prototype),
        TA_TAG = UNCURRY(Object.getOwnPropertyDescriptor(TYPED_PROTOTYPE, SYMBOL_TO_STRING_TAG).get),
        TA_OFFSET = UNCURRY(Object.getOwnPropertyDescriptor(TYPED_PROTOTYPE, 'byteOffset').get),
        TA_BYTES = UNCURRY(Object.getOwnPropertyDescriptor(TYPED_PROTOTYPE, 'byteLength').get),
        DV_OFFSET = UNCURRY(Object.getOwnPropertyDescriptor(DataView.prototype, 'byteOffset').get),
        DV_BYTES = UNCURRY(Object.getOwnPropertyDescriptor(DataView.prototype, 'byteLength').get),
        AB_DETACHED = UNCURRY(Object.getOwnPropertyDescriptor(ArrayBuffer.prototype, 'detached').get),
        AB_TRANSFER = UNCURRY(ArrayBuffer.prototype.transfer),
        VIEW_TYPES = { __proto__: null, Int8Array: Int8Array, Uint8Array: Uint8Array, Uint8ClampedArray: Uint8ClampedArray, Int16Array: Int16Array,
          Uint16Array: Uint16Array, Int32Array: Int32Array, Uint32Array: Uint32Array, Float32Array: Float32Array, Float64Array: Float64Array,
          BigInt64Array: BigInt64Array, BigUint64Array: BigUint64Array, Float16Array: typeof Float16Array === 'function' ? Float16Array : undefined },
        DATA_VIEW = DataView;
    // What a view of a buffer is, or null for what is not a view.
    function viewOf(v) {
      var type, ctor, buffer, offset, size;
      if (!IS_VIEW(v)) return null;
      type = TA_TAG(v);
      if (type === undefined) {
        buffer = DV_BUFFER(v);
        offset = AB_DETACHED(buffer) ? 0 : DV_OFFSET(v);
        size = AB_DETACHED(buffer) ? 0 : DV_BYTES(v);
        ctor = DATA_VIEW;
      } else {
        buffer = TA_BUFFER(v);
        offset = TA_OFFSET(v);
        size = TA_BYTES(v);
        ctor = VIEW_TYPES[type];
      }
      return { __proto__: null, ctor: ctor, elementSize: ctor === DATA_VIEW ? 1 : ctor.BYTES_PER_ELEMENT, buffer: buffer, byteOffset: offset,
        byteLength: size, length: ctor === DATA_VIEW ? size : size / ctor.BYTES_PER_ELEMENT };
    }
    native.streamsSupport({
      __proto__: null,
      Uint8Array: SAFE_UINT8,
      streamOf: function (v) { return RS_SLOT.get(v); },
      objectOf: function (record) { return record.self; },
      callAs: native.callAs,
      resolve: PROMISE_RESOLVE,
      then: function (promise, fulfilled, rejected) { return PROMISE_THEN(promise, fulfilled, rejected); },
      promise: function (executor) { return new SAFE_PROMISE(executor); },
      view: viewOf,
      detached: function (buffer) { return AB_DETACHED(buffer); },
      bufferLength: function (buffer) { return AB_BYTE_LENGTH(buffer); },
      transfer: function (buffer) { return AB_TRANSFER(buffer); },
      allocate: function (size) { return new SAFE_ARRAY_BUFFER(size); },
      make: function (ctor, buffer, offset, length) { return new ctor(buffer, offset, length); },
      copy: function (from, fromOffset, to, toOffset, size) { TA_SET(new SAFE_UINT8(to, toOffset, size), new SAFE_UINT8(from, fromOffset, size)); },
      clone: function (buffer, offset, size) {
        var copy = new SAFE_ARRAY_BUFFER(size);
        TA_SET(new SAFE_UINT8(copy), new SAFE_UINT8(buffer, offset, size));
        return copy;
      },
      close: rsClose,
      error: rsError,
      cancel: rsCancel,
      release: rsReleaseReader,
      read: rsReadWith,
      defaultReader: function (stream) { return RSR_SLOT.get(new ReadableStreamDefaultReader(stream.self)); },
      byobRecord: function (stream) { return readerRecord(undefined, true, stream); },
      byteStream: function (pull, cancel) { return RS_SLOT.get(new ReadableStream({ __proto__: null, type: 'bytes', pull: pull, cancel: cancel })); },
      numRequests: function (reader) { return reader.requests.length; },
      addRequest: function (reader, resolve, reject) { reader.requests.push({ resolve: resolve, reject: reject }); },
      fulfill: function (reader, value, done) { reader.requests.shift().resolve({ value: value, done: done }); }
    });
    // The bodies of net.js, which makes byte streams and gives them its bytes without the page's own enqueue.
    native.shared.byteStream = {
      __proto__: null,
      enqueue: function (controller, chunk) { if (TA_LENGTH(chunk) > 0) bytes().enqueue(controller, chunk); },
      close: function (controller) { bytes().close(controller); },
      error: function (controller, e) { bytes().error(controller, e); }
    };

    // ---- TextDecoderStream and TextEncoderStream, on the native TextDecoder and TextEncoder
    if (typeof g.TextDecoder === 'function' && typeof g.TextEncoder === 'function') (function () {
      var NATIVE_DECODER = g.TextDecoder, NATIVE_ENCODER = g.TextEncoder,
          DECODE = UNCURRY(NATIVE_DECODER.prototype.decode), ENCODE = UNCURRY(NATIVE_ENCODER.prototype.encode),
          DEC_ENCODING = UNCURRY(Object.getOwnPropertyDescriptor(NATIVE_DECODER.prototype, 'encoding').get),
          DEC_FATAL = UNCURRY(Object.getOwnPropertyDescriptor(NATIVE_DECODER.prototype, 'fatal').get),
          DEC_IGNORE_BOM = UNCURRY(Object.getOwnPropertyDescriptor(NATIVE_DECODER.prototype, 'ignoreBOM').get),
          SAFE_STRING = String, UINT8_ARRAY = Uint8Array, DECODER_STATES = new SAFE_WEAK_MAP(), ENCODER_STATES = new SAFE_WEAK_MAP();
      function stateOf(map, o) {
        var st = WEAK_MAP_GET(map, o);
        if (!st) throw new TypeError('Illegal invocation');
        return st;
      }
      class TextDecoderStream {
        constructor(label = undefined, options) {
          var dec, ts;
          try { dec = new NATIVE_DECODER(label === undefined ? 'utf-8' : label, options); } catch (e) {
            if (e instanceof RangeError) throw new RangeError("Failed to construct 'TextDecoderStream': The encoding label provided ('" + String(label) + "') is invalid.");
            throw e;
          }
          ts = new TransformStream({
            __proto__: null,
            transform: function (chunk, controller) {
              var text;
              if (!isBytes(chunk)) throw new TypeError("Failed to execute 'write' on 'TextDecoderStream': The provided value is not of type '(ArrayBuffer or ArrayBufferView)'");
              text = DECODE(dec, chunk, { __proto__: null, stream: true });
              if (text.length > 0) tsEnqueueInto(controller, text);
            },
            flush: function (controller) {
              var text = DECODE(dec);
              if (text.length > 0) tsEnqueueInto(controller, text);
            }
          });
          WEAK_MAP_SET(DECODER_STATES, this, { dec: dec, ts: TS_SLOT.get(ts) });
        }
        get encoding() { return DEC_ENCODING(stateOf(DECODER_STATES, this).dec); }
        get fatal() { return DEC_FATAL(stateOf(DECODER_STATES, this).dec); }
        get ignoreBOM() { return DEC_IGNORE_BOM(stateOf(DECODER_STATES, this).dec); }
        get readable() { return stateOf(DECODER_STATES, this).ts.readable.self; }
        get writable() { return stateOf(DECODER_STATES, this).ts.writable.self; }
      }
      tag(TextDecoderStream, 'TextDecoderStream');
      def(g, 'TextDecoderStream', TextDecoderStream);
      class TextEncoderStream {
        constructor() {
          var enc = new NATIVE_ENCODER(), pending = null, ts;
          ts = new TransformStream({
            __proto__: null,
            transform: function (chunk, controller) {
              var text = SAFE_STRING(chunk), last, bytes;
              if (pending !== null) { text = pending + text; pending = null; }
              if (text.length > 0) {
                last = text.charCodeAt(text.length - 1);
                if (last >= 0xD800 && last <= 0xDBFF) {
                  pending = text.charAt(text.length - 1);
                  text = STRING_SLICE(text, 0, text.length - 1);
                }
              }
              bytes = new UINT8_ARRAY(ENCODE(enc, text));
              if (bytes.length > 0) tsEnqueueInto(controller, bytes);
            },
            flush: function (controller) {
              if (pending !== null) tsEnqueueInto(controller, new UINT8_ARRAY([0xEF, 0xBF, 0xBD]));
            }
          });
          WEAK_MAP_SET(ENCODER_STATES, this, { ts: TS_SLOT.get(ts) });
        }
        get encoding() { stateOf(ENCODER_STATES, this); return 'utf-8'; }
        get readable() { return stateOf(ENCODER_STATES, this).ts.readable.self; }
        get writable() { return stateOf(ENCODER_STATES, this).ts.writable.self; }
      }
      tag(TextEncoderStream, 'TextEncoderStream');
      def(g, 'TextEncoderStream', TextEncoderStream);
    })();

    // ---- CompressionStream and DecompressionStream, on the native zlib
    if (typeof native.zlibOpen === 'function') (function () {
      var FORMATS = { __proto__: null, 'gzip': 0, 'deflate': 1, 'deflate-raw': 2 }, SAFE_STRING = String, ZLIB_STATES = new SAFE_WEAK_MAP();
      function zlibSetUp(self, count, format, who, compress) {
        var f, z, ts;
        if (count < 1) throw new TypeError("Failed to construct '" + who + "': 1 argument required, but only 0 present.");
        f = SAFE_STRING(format);
        if (FORMATS[f] === undefined) throw new TypeError("Failed to construct '" + who + "': Unsupported compression format: '" + f + "'");
        z = native.zlibOpen(FORMATS[f], compress);
        ts = new TransformStream({
          __proto__: null,
          transform: function (chunk, controller) {
            var out;
            if (!isBytes(chunk)) throw new TypeError("The provided value is not of type '(ArrayBuffer or ArrayBufferView)'.");
            out = native.zlibWrite(z, chunk);
            if (out !== undefined) tsEnqueueInto(controller, out);
          },
          flush: function (controller) {
            var out = native.zlibFlush(z);
            if (out !== undefined) tsEnqueueInto(controller, out);
          },
          cancel: function () { native.zlibEnd(z); }
        });
        WEAK_MAP_SET(ZLIB_STATES, self, TS_SLOT.get(ts));
      }
      function zlibOf(o) {
        var ts = WEAK_MAP_GET(ZLIB_STATES, o);
        if (!ts) throw new TypeError('Illegal invocation');
        return ts;
      }
      class CompressionStream {
        constructor(format) { zlibSetUp(this, arguments.length, format, 'CompressionStream', true); }
        get readable() { return zlibOf(this).readable.self; }
        get writable() { return zlibOf(this).writable.self; }
      }
      tag(CompressionStream, 'CompressionStream');
      def(g, 'CompressionStream', CompressionStream);
      class DecompressionStream {
        constructor(format) { zlibSetUp(this, arguments.length, format, 'DecompressionStream', false); }
        get readable() { return zlibOf(this).readable.self; }
        get writable() { return zlibOf(this).writable.self; }
      }
      tag(DecompressionStream, 'DecompressionStream');
      def(g, 'DecompressionStream', DecompressionStream);
    })();
  })();
