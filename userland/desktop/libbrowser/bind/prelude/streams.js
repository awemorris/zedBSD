// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- ReadableStream: the default stream, with its default reader and default controller ; WritableStream, TransformStream, piping and the text and queuing strategy classes follow it
  (function () {
    var TOKEN = {};
    // The underlying source of each controller: { source, pull, cancel, size, t: native.incumbent() of the script that made
    // the stream }; its methods run with the realm of that script as the incumbent (HTML's callback context).
    var SOURCES = new SAFE_WEAK_MAP();
    // The part of byte streams (type: 'bytes') is the script group "streams-bytes" (bind/surface-js/streams-bytes.js),
    // taken when a window first needs it.  A byte stream has _bytes, its controller is the group's.
    var BYTES = null;
    function bytes() {
      if (BYTES === null) BYTES = native.surfaceGroup('streams-bytes').internal;
      return BYTES;
    }
    function noop() { }
    function rsReject(e) { return PROMISE_REJECT(e); }
    function rsClose(stream) {
      var reader = stream._reader, requests;
      stream._state = 'closed';
      if (reader) {
        // The reads of a BYOB reader wait on: its byobRequest is what answers them.
        if (!reader._byob) {
          requests = reader._requests;
          reader._requests = [];
          requests.forEach(function (r) { r.resolve({ value: undefined, done: true }); });
        }
        reader._closedResolve(undefined);
      }
    }
    function rsError(stream, e) {
      var reader = stream._reader, requests, c = stream._controller;
      stream._state = 'errored';
      stream._storedError = e;
      if (stream._bytes) bytes().errorSteps(c);
      else {
        c._queue = [];
        c._queueTotalSize = 0;
      }
      if (reader) {
        requests = reader._requests;
        reader._requests = [];
        requests.forEach(function (r) { r.reject(e); });
        reader._closedReject(e);
      }
    }
    function desiredSize(c) {
      var s = c._stream;
      if (s._state === 'errored') return null;
      if (s._state === 'closed') return 0;
      return c._hwm - c._queueTotalSize;
    }
    function shouldCallPull(c) {
      var s = c._stream;
      if (s._state !== 'readable' || c._closeRequested || !c._started) return false;
      if (s._reader && s._reader._requests.length > 0) return true;
      return desiredSize(c) > 0;
    }
    function callPullIfNeeded(c) {
      var result, u = WEAK_MAP_GET(SOURCES, c);
      if (!shouldCallPull(c)) return;
      if (c._pulling) { c._pullAgain = true; return; }
      c._pulling = true;
      try { result = PROMISE_RESOLVE(u.pull ? native.callAs(u.t, u.pull, u.source, c) : undefined); } catch (e) { c._pulling = false; rcError(c, e); return; }
      PROMISE_THEN(result, function () {
        c._pulling = false;
        if (c._pullAgain) { c._pullAgain = false; callPullIfNeeded(c); }
      }, function (e) { rcError(c, e); });
    }
    function rsCancel(stream, reason) {
      var c = stream._controller, u = WEAK_MAP_GET(SOURCES, c), result;
      stream._disturbed = true;
      if (stream._state === 'closed') return PROMISE_RESOLVE(undefined);
      if (stream._state === 'errored') return rsReject(stream._storedError);
      rsClose(stream);
      if (stream._bytes) {
        try { result = bytes().cancel(c, reason); } catch (e) { return rsReject(e); }
      } else {
        c._queue = [];
        c._queueTotalSize = 0;
        try { result = u.cancel ? native.callAs(u.t, u.cancel, u.source, reason) : undefined; } catch (e) { return rsReject(e); }
      }
      return PROMISE_THEN(PROMISE_RESOLVE(result), function () { return undefined; });
    }
    // Reads a chunk and hands the result to resolve({ value, done }) or reject(e), with no promise in between.
    function rsReadWith(reader, resolve, reject) {
      var s = reader._stream, c, entry;
      if (!s) { reject(new TypeError('This reader has released its stream, and cannot read from it')); return; }
      s._disturbed = true;
      if (s._state === 'closed') { resolve({ value: undefined, done: true }); return; }
      if (s._state === 'errored') { reject(s._storedError); return; }
      if (s._bytes) { bytes().pullSteps(s._controller, resolve, reject); return; }
      c = s._controller;
      if (c._queue.length > 0) {
        entry = c._queue.shift();
        c._queueTotalSize -= entry.size;
        if (c._queueTotalSize < 0) c._queueTotalSize = 0;
        if (c._closeRequested && c._queue.length === 0) rsClose(s);
        else callPullIfNeeded(c);
        resolve({ value: entry.value, done: false });
        return;
      }
      reader._requests.push({ resolve: resolve, reject: reject });
      callPullIfNeeded(c);
    }
    function rsRead(reader) {
      return new SAFE_PROMISE(function (resolve, reject) { rsReadWith(reader, resolve, reject); });
    }
    function rsReleaseReader(reader) {
      var s = reader._stream, e, requests;
      if (!s) return;
      if (s._bytes) bytes().releaseSteps(s._controller);
      e = new TypeError(reader._byob ? 'Releasing BYOB reader' : 'This reader has released its stream, and no longer learns when it closes');
      if (s._state === 'readable') reader._closedReject(e);
      else { reader._closedPromise = PROMISE_REJECT(e); PROMISE_THEN(reader._closedPromise, undefined, noop); }
      requests = reader._requests;
      reader._requests = [];
      requests.forEach(function (r) { r.reject(e); });
      s._reader = null;
      reader._stream = null;
    }
    function rcCanCloseOrEnqueue(c) { return !c._closeRequested && c._stream._state === 'readable'; }
    function rcEnqueue(c, chunk) {
      var s = c._stream, u = WEAK_MAP_GET(SOURCES, c), request, size = 1;
      if (s._reader && s._reader._requests.length > 0) {
        request = s._reader._requests.shift();
        request.resolve({ value: chunk, done: false });
      } else {
        try {
          if (u.size) size = Number(native.callAs(u.t, u.size, undefined, chunk));
          if (!isFinite(size) || size < 0) throw new RangeError('The size a queuing strategy gives a chunk has to be a finite number of 0 or more');
        } catch (e) { rcError(c, e); throw e; }
        c._queue.push({ value: chunk, size: size });
        c._queueTotalSize += size;
      }
      callPullIfNeeded(c);
    }
    function rcClose(c) {
      if (!rcCanCloseOrEnqueue(c)) return;
      c._closeRequested = true;
      if (c._queue.length === 0) rsClose(c._stream);
    }
    function rcError(c, e) {
      if (c._stream._state === 'readable') rsError(c._stream, e);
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
        hidden(this, '_stream', stream);
        hidden(this, '_queue', []);
        hidden(this, '_queueTotalSize', 0);
        hidden(this, '_started', false);
        hidden(this, '_pulling', false);
        hidden(this, '_pullAgain', false);
        hidden(this, '_closeRequested', false);
        hidden(this, '_hwm', 1);
      }
      get desiredSize() { return desiredSize(this); }
      enqueue(chunk = undefined) {
        if (!rcCanCloseOrEnqueue(this)) throw new TypeError('Failed to execute \'enqueue\' on \'ReadableStreamDefaultController\': Cannot enqueue a chunk into a closed or closing stream');
        rcEnqueue(this, chunk);
      }
      close() {
        if (!rcCanCloseOrEnqueue(this)) throw new TypeError('Failed to execute \'close\' on \'ReadableStreamDefaultController\': The stream is not in a state that permits close');
        rcClose(this);
      }
      error(e = undefined) { rcError(this, e); }
    }
    tag(ReadableStreamDefaultController, 'ReadableStreamDefaultController');
    def(g, 'ReadableStreamDefaultController', ReadableStreamDefaultController);

    class ReadableStreamDefaultReader {
      constructor(stream) {
        if (!(stream instanceof ReadableStream)) throw new TypeError("Failed to construct 'ReadableStreamDefaultReader': parameter 1 is not of type 'ReadableStream'");
        if (stream._reader) throw new TypeError("Failed to construct 'ReadableStreamDefaultReader': The stream is locked: another reader holds it");
        var self = this;
        BRAND_PLATFORM(this, 'ReadableStreamDefaultReader');
        hidden(this, '_stream', stream);
        hidden(this, '_requests', []);
        hidden(this, '_closedResolve', undefined);
        hidden(this, '_closedReject', undefined);
        hidden(this, '_closedPromise', new SAFE_PROMISE(function (resolve, reject) { self._closedResolve = resolve; self._closedReject = reject; }));
        PROMISE_THEN(this._closedPromise, undefined, noop);
        stream._reader = this;
        if (stream._state === 'closed') this._closedResolve(undefined);
        else if (stream._state === 'errored') this._closedReject(stream._storedError);
      }
      get closed() { return this._closedPromise; }
      read() { return rsRead(this); }
      releaseLock() { rsReleaseReader(this); }
      cancel(reason = undefined) {
        if (!this._stream) return rsReject(new TypeError('This reader has released its stream, and cannot cancel it'));
        return rsCancel(this._stream, reason);
      }
    }
    tag(ReadableStreamDefaultReader, 'ReadableStreamDefaultReader');
    def(g, 'ReadableStreamDefaultReader', ReadableStreamDefaultReader);

    class ReadableStream {
      constructor(underlyingSource = undefined, strategy) {
        var source = underlyingSource === undefined || underlyingSource === null ? {} : underlyingSource, c, start, pull, cancel, hwm = 1, size, by,
            type, isByte = false, autoAllocate;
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
        hidden(this, '_state', 'readable');
        hidden(this, '_reader', null);
        hidden(this, '_disturbed', false);
        hidden(this, '_storedError', undefined);
        hidden(this, '_bytes', isByte);
        if (isByte) {
          c = bytes().createController(this, source, pull, cancel, by, hwm, autoAllocate);
          hidden(this, '_controller', c);
          WEAK_MAP_SET(SOURCES, c, { __proto__: null, stream: this });
          bytes().start(c, start);
          return;
        }
        c = new ReadableStreamDefaultController(TOKEN, this);
        hidden(this, '_controller', c);
        c._hwm = hwm;
        WEAK_MAP_SET(SOURCES, c, { source: source, pull: pull, cancel: cancel, size: size, t: by });
        PROMISE_THEN(PROMISE_RESOLVE(start ? native.callAs(by, start, source, c) : undefined), function () {
          c._started = true;
          callPullIfNeeded(c);
        }, function (e) { rcError(c, e); });
      }
      get locked() { return this._reader !== null && this._reader !== undefined; }
      getReader(options = undefined) {
        var mode = options === undefined || options === null ? undefined : options.mode;
        if (mode === undefined) return new ReadableStreamDefaultReader(this);
        mode = '' + mode;
        if (mode !== 'byob') throw new TypeError("Failed to execute 'getReader' on 'ReadableStream': Failed to read the 'mode' property from 'ReadableStreamGetReaderOptions': The provided value '" + mode + "' is not a valid enum value of type ReadableStreamReaderMode.");
        if (!this._bytes) throw new TypeError("Failed to execute 'getReader' on 'ReadableStream': Cannot use a BYOB reader with a non-byte stream");
        if (this._reader) throw new TypeError("Failed to execute 'getReader' on 'ReadableStream': The stream is locked: another reader holds it");
        return bytes().newReader(this);
      }
      cancel(reason = undefined) {
        if (this.locked) return rsReject(new TypeError("Failed to execute 'cancel' on 'ReadableStream': Cannot cancel a stream that already has a reader"));
        return rsCancel(this, reason);
      }
    }
    tag(ReadableStream, 'ReadableStream');
    def(g, 'ReadableStream', ReadableStream);

    // The class an object was made by (a brand), so a method called on another object is refused.
    var BRANDS = new SAFE_WEAK_MAP();
    var B_COUNT = {}, B_BYTES = {}, B_WS = {}, B_WS_WRITER = {}, B_WS_CONTROLLER = {}, B_TS = {}, B_TS_CONTROLLER = {};
    function brand(o, k) { WEAK_MAP_SET(BRANDS, o, k); }
    function isBrand(o, k) { return WEAK_MAP_GET(BRANDS, o) === k; }
    function checkBrand(o, k) { if (WEAK_MAP_GET(BRANDS, o) !== k) throw new TypeError('Illegal invocation'); }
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
      constructor(init) { hidden(this, '_hwm', strategyInit(init, 'CountQueuingStrategy')); brand(this, B_COUNT); }
      get highWaterMark() { checkBrand(this, B_COUNT); return this._hwm; }
      get size() { checkBrand(this, B_COUNT); return countSize; }
    }
    tag(CountQueuingStrategy, 'CountQueuingStrategy');
    def(g, 'CountQueuingStrategy', CountQueuingStrategy);
    class ByteLengthQueuingStrategy {
      constructor(init) { hidden(this, '_hwm', strategyInit(init, 'ByteLengthQueuingStrategy')); brand(this, B_BYTES); }
      get highWaterMark() { checkBrand(this, B_BYTES); return this._hwm; }
      get size() { checkBrand(this, B_BYTES); return byteLengthSize; }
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
    var SINKS = new SAFE_WEAK_MAP();
    var CLOSE = {};
    function wsCloseQueuedOrInFlight(s) { return s._closeRequest !== null || s._inFlightCloseRequest !== null; }
    function wsHasOperationInFlight(s) { return s._inFlightWriteRequest !== null || s._inFlightCloseRequest !== null; }
    function wcDesiredSize(c) { return c._hwm - c._queueTotalSize; }
    function wcBackpressure(c) { return wcDesiredSize(c) <= 0; }
    function wcDequeue(c) {
      var e = c._queue.shift();
      c._queueTotalSize -= e.size;
      if (c._queueTotalSize < 0) c._queueTotalSize = 0;
      return e.value;
    }
    function wcErrorIfNeeded(c, e) { if (c._stream._state === 'writable') wsStartErroring(c._stream, e); }
    function wcChunkSize(c, chunk) {
      var u = WEAK_MAP_GET(SINKS, c);
      if (!u.size) return 1;
      try { return Number(native.callAs(u.t, u.size, undefined, chunk)); } catch (e) { wcErrorIfNeeded(c, e); return 1; }
    }
    function wcAdvance(c) {
      var s = c._stream, head;
      if (!c._started || s._inFlightWriteRequest !== null) return;
      if (s._state === 'closed' || s._state === 'errored') return;
      if (s._state === 'erroring') { wsFinishErroring(s); return; }
      if (c._queue.length === 0) return;
      head = c._queue[0].value;
      if (head === CLOSE) wcProcessClose(c);
      else wcProcessWrite(c, head);
    }
    function sinkWrite(u, c, chunk) {
      try { return PROMISE_RESOLVE(u.write ? native.callAs(u.t, u.write, u.sink, chunk, c) : undefined); } catch (e) { return PROMISE_REJECT(e); }
    }
    function sinkClose(u) {
      try { return PROMISE_RESOLVE(u.close ? native.callAs(u.t, u.close, u.sink) : undefined); } catch (e) { return PROMISE_REJECT(e); }
    }
    function sinkAbort(u, reason) {
      try { return PROMISE_RESOLVE(u.abort ? native.callAs(u.t, u.abort, u.sink, reason) : undefined); } catch (e) { return PROMISE_REJECT(e); }
    }
    function wcProcessWrite(c, chunk) {
      var s = c._stream, u = WEAK_MAP_GET(SINKS, c);
      s._inFlightWriteRequest = s._writeRequests.shift();
      PROMISE_THEN(sinkWrite(u, c, chunk), function () {
        var state = s._state;
        dResolve(s._inFlightWriteRequest, undefined);
        s._inFlightWriteRequest = null;
        wcDequeue(c);
        if (!wsCloseQueuedOrInFlight(s) && state === 'writable') wsUpdateBackpressure(s, wcBackpressure(c));
        wcAdvance(c);
      }, function (e) {
        dReject(s._inFlightWriteRequest, e);
        s._inFlightWriteRequest = null;
        wsDealWithRejection(s, e);
      });
    }
    function wcProcessClose(c) {
      var s = c._stream, u = WEAK_MAP_GET(SINKS, c);
      s._inFlightCloseRequest = s._closeRequest;
      s._closeRequest = null;
      wcDequeue(c);
      PROMISE_THEN(sinkClose(u), function () {
        dResolve(s._inFlightCloseRequest, undefined);
        s._inFlightCloseRequest = null;
        if (s._state === 'erroring') {
          s._storedError = undefined;
          if (s._pendingAbortRequest !== null) { dResolve(s._pendingAbortRequest.d, undefined); s._pendingAbortRequest = null; }
        }
        s._state = 'closed';
        if (s._writer) dResolve(s._writer._closed, undefined);
      }, function (e) {
        dReject(s._inFlightCloseRequest, e);
        s._inFlightCloseRequest = null;
        if (s._pendingAbortRequest !== null) { dReject(s._pendingAbortRequest.d, e); s._pendingAbortRequest = null; }
        wsDealWithRejection(s, e);
      });
    }
    function wcWrite(c, chunk, size) {
      var s = c._stream;
      try {
        if (!(size >= 0) || size === Infinity) throw new RangeError('The size a queuing strategy gives a chunk has to be a finite number of 0 or more');
        c._queue.push({ value: chunk, size: size });
        c._queueTotalSize += size;
      } catch (e) { wcErrorIfNeeded(c, e); return; }
      if (!wsCloseQueuedOrInFlight(s) && s._state === 'writable') wsUpdateBackpressure(s, wcBackpressure(c));
      wcAdvance(c);
    }
    function rejectedD(e) { var d = dNew(); dRejectHandled(d, e); return d; }
    function wrEnsureRejected(w, field, e) {
      var d = w[field];
      if (d.state === 'pending') dRejectHandled(d, e);
      else w[field] = rejectedD(e);
    }
    function wsRejectCloseAndClosed(s) {
      if (s._closeRequest !== null) { dReject(s._closeRequest, s._storedError); s._closeRequest = null; }
      if (s._writer) wrEnsureRejected(s._writer, '_closed', s._storedError);
    }
    function wsStartErroring(s, reason) {
      s._state = 'erroring';
      s._storedError = reason;
      if (s._writer) wrEnsureRejected(s._writer, '_ready', reason);
      if (!wsHasOperationInFlight(s) && s._controller._started) wsFinishErroring(s);
    }
    function wsFinishErroring(s) {
      var c = s._controller, e = s._storedError, req;
      s._state = 'errored';
      c._queue = [];
      c._queueTotalSize = 0;
      s._writeRequests.forEach(function (r) { dReject(r, e); });
      s._writeRequests = [];
      req = s._pendingAbortRequest;
      if (req === null) { wsRejectCloseAndClosed(s); return; }
      s._pendingAbortRequest = null;
      if (req.wasAlreadyErroring) { dReject(req.d, e); wsRejectCloseAndClosed(s); return; }
      PROMISE_THEN(sinkAbort(WEAK_MAP_GET(SINKS, c), req.reason), function () {
        dResolve(req.d, undefined);
        wsRejectCloseAndClosed(s);
      }, function (err) {
        dReject(req.d, err);
        wsRejectCloseAndClosed(s);
      });
    }
    function wsDealWithRejection(s, e) {
      if (s._state === 'writable') wsStartErroring(s, e);
      else if (s._state === 'erroring') wsFinishErroring(s);
    }
    function wsUpdateBackpressure(s, bp) {
      var w = s._writer;
      if (w && bp !== s._backpressure) {
        if (bp) w._ready = dNew();
        else dResolve(w._ready, undefined);
      }
      s._backpressure = bp;
    }
    function wsAbort(s, reason) {
      var state = s._state, wasAlreadyErroring = false, d;
      if (state === 'closed' || state === 'errored') return PROMISE_RESOLVE(undefined);
      abort(controllerOf(s._controller._abort).signal, reason);
      state = s._state;
      if (state === 'closed' || state === 'errored') return PROMISE_RESOLVE(undefined);
      if (s._pendingAbortRequest !== null) return s._pendingAbortRequest.d.promise;
      if (state === 'erroring') { wasAlreadyErroring = true; reason = undefined; }
      d = dNew();
      s._pendingAbortRequest = { d: d, reason: reason, wasAlreadyErroring: wasAlreadyErroring };
      if (!wasAlreadyErroring) wsStartErroring(s, reason);
      return d.promise;
    }
    function wsClose(s) {
      var state = s._state, d, w = s._writer;
      if (state === 'closed' || state === 'errored') return rsReject(new TypeError('Failed to execute \'close\' on \'WritableStream\': The stream is not in a state that permits close'));
      d = dNew();
      s._closeRequest = d;
      if (w && s._backpressure && state === 'writable') dResolve(w._ready, undefined);
      s._controller._queue.push({ value: CLOSE, size: 0 });
      wcAdvance(s._controller);
      return d.promise;
    }
    function wrWrite(w, chunk) {
      var s = w._stream, c, size, state, d;
      if (!s) return rsReject(new TypeError('Failed to execute \'write\' on \'WritableStreamDefaultWriter\': This writer has released its stream, and cannot write to it'));
      c = s._controller;
      size = wcChunkSize(c, chunk);
      if (s !== w._stream) return rsReject(new TypeError('Failed to execute \'write\' on \'WritableStreamDefaultWriter\': This writer has released its stream, and cannot write to it'));
      state = s._state;
      if (state === 'errored') return rsReject(s._storedError);
      if (wsCloseQueuedOrInFlight(s) || state === 'closed') return rsReject(new TypeError('Failed to write to a writable stream: The stream is closing or closed'));
      if (state === 'erroring') return rsReject(s._storedError);
      d = dNew();
      s._writeRequests.push(d);
      wcWrite(c, chunk, size);
      return d.promise;
    }
    function wrRelease(w) {
      var s = w._stream, e;
      if (!s) return;
      e = new TypeError('This writer has released its stream, and no longer learns what becomes of it');
      wrEnsureRejected(w, '_ready', e);
      wrEnsureRejected(w, '_closed', e);
      s._writer = null;
      w._stream = null;
    }
    function wrDesiredSize(w) {
      var s = w._stream;
      if (!s) throw new TypeError('Failed to execute \'desiredSize\' on \'WritableStreamDefaultWriter\': This writer has released its stream, and no longer learns what becomes of it');
      if (s._state === 'errored' || s._state === 'erroring') return null;
      if (s._state === 'closed') return 0;
      return wcDesiredSize(s._controller);
    }

    class WritableStreamDefaultController {
      constructor(token = undefined, stream) {
        if (token !== TOKEN) throw new TypeError('Illegal constructor');
        hidden(this, '_stream', stream);
        hidden(this, '_queue', []);
        hidden(this, '_queueTotalSize', 0);
        hidden(this, '_started', false);
        hidden(this, '_hwm', 1);
        hidden(this, '_abort', new AbortController());
        BRAND_PLATFORM(this, 'WritableStreamDefaultController');
        brand(this, B_WS_CONTROLLER);
      }
      get signal() { checkBrand(this, B_WS_CONTROLLER); return controllerOf(this._abort).signal; }
      error(e = undefined) {
        checkBrand(this, B_WS_CONTROLLER);
        if (this._stream._state === 'writable') wsStartErroring(this._stream, e);
      }
    }
    tag(WritableStreamDefaultController, 'WritableStreamDefaultController');
    def(g, 'WritableStreamDefaultController', WritableStreamDefaultController);

    class WritableStreamDefaultWriter {
      constructor(stream) {
        var state;
        if (!isBrand(stream, B_WS)) throw new TypeError("Failed to construct 'WritableStreamDefaultWriter': parameter 1 is not of type 'WritableStream'");
        if (stream._writer) throw new TypeError("Failed to construct 'WritableStreamDefaultWriter': The stream is locked: another writer holds it");
        hidden(this, '_stream', stream);
        BRAND_PLATFORM(this, 'WritableStreamDefaultWriter');
        brand(this, B_WS_WRITER);
        stream._writer = this;
        state = stream._state;
        if (state === 'writable') {
          hidden(this, '_ready', dNew());
          if (wsCloseQueuedOrInFlight(stream) || !stream._backpressure) dResolve(this._ready, undefined);
          hidden(this, '_closed', dNew());
        } else if (state === 'erroring') {
          hidden(this, '_ready', rejectedD(stream._storedError));
          hidden(this, '_closed', dNew());
        } else if (state === 'closed') {
          hidden(this, '_ready', dNew());
          dResolve(this._ready, undefined);
          hidden(this, '_closed', dNew());
          dResolve(this._closed, undefined);
        } else {
          hidden(this, '_ready', rejectedD(stream._storedError));
          hidden(this, '_closed', rejectedD(stream._storedError));
        }
      }
      get closed() { return isBrand(this, B_WS_WRITER) ? this._closed.promise : brandReject(); }
      get ready() { return isBrand(this, B_WS_WRITER) ? this._ready.promise : brandReject(); }
      get desiredSize() { checkBrand(this, B_WS_WRITER); return wrDesiredSize(this); }
      abort(reason = undefined) {
        if (!isBrand(this, B_WS_WRITER)) return brandReject();
        if (!this._stream) return rsReject(new TypeError('Failed to execute \'abort\' on \'WritableStreamDefaultWriter\': This writer has released its stream, and cannot abort it'));
        return wsAbort(this._stream, reason);
      }
      close() {
        var s = this._stream;
        if (!isBrand(this, B_WS_WRITER)) return brandReject();
        if (!s) return rsReject(new TypeError('Failed to execute \'close\' on \'WritableStreamDefaultWriter\': This writer has released its stream, and cannot close it'));
        if (wsCloseQueuedOrInFlight(s)) return rsReject(new TypeError('Failed to execute \'close\' on \'WritableStreamDefaultWriter\': Cannot close a closing or closed stream'));
        return wsClose(s);
      }
      releaseLock() { checkBrand(this, B_WS_WRITER); wrRelease(this); }
      write(chunk = undefined) { return isBrand(this, B_WS_WRITER) ? wrWrite(this, chunk) : brandReject(); }
    }
    tag(WritableStreamDefaultWriter, 'WritableStreamDefaultWriter');
    def(g, 'WritableStreamDefaultWriter', WritableStreamDefaultWriter);

    class WritableStream {
      constructor(underlyingSink = undefined, strategy) {
        var sink = underlyingSink === undefined || underlyingSink === null ? {} : underlyingSink, c, start, st, by;
        if (typeof sink !== 'object' && typeof sink !== 'function') throw new TypeError("Failed to construct 'WritableStream': The underlying sink is not an object");
        if (sink.type !== undefined) throw new RangeError("Failed to construct 'WritableStream': Invalid type is specified");
        st = strategyOf(strategy, 1, 'WritableStream');
        start = sinkMethod(sink, 'start', 'WritableStream');
        by = native.incumbent();
        BRAND_PLATFORM(this, 'WritableStream');
        brand(this, B_WS);
        hidden(this, '_state', 'writable');
        hidden(this, '_storedError', undefined);
        hidden(this, '_writer', null);
        hidden(this, '_writeRequests', []);
        hidden(this, '_inFlightWriteRequest', null);
        hidden(this, '_closeRequest', null);
        hidden(this, '_inFlightCloseRequest', null);
        hidden(this, '_pendingAbortRequest', null);
        hidden(this, '_backpressure', false);
        c = new WritableStreamDefaultController(TOKEN, this);
        hidden(this, '_controller', c);
        c._hwm = st.hwm;
        WEAK_MAP_SET(SINKS, c, {
          sink: sink, write: sinkMethod(sink, 'write', 'WritableStream'), close: sinkMethod(sink, 'close', 'WritableStream'),
          abort: sinkMethod(sink, 'abort', 'WritableStream'), size: st.size, t: by
        });
        this._backpressure = wcBackpressure(c);
        var self = this;
        PROMISE_THEN(PROMISE_RESOLVE(start ? native.callAs(by, start, sink, c) : undefined), function () {
          c._started = true;
          wcAdvance(c);
        }, function (e) {
          c._started = true;
          wsDealWithRejection(self, e);
        });
      }
      get locked() { checkBrand(this, B_WS); return this._writer !== null && this._writer !== undefined; }
      abort(reason = undefined) {
        if (!isBrand(this, B_WS)) return brandReject();
        if (this._writer !== null) return rsReject(new TypeError("Failed to execute 'abort' on 'WritableStream': Cannot abort a locked stream"));
        return wsAbort(this, reason);
      }
      close() {
        if (!isBrand(this, B_WS)) return brandReject();
        if (this._writer !== null) return rsReject(new TypeError("Failed to execute 'close' on 'WritableStream': Cannot close a locked stream"));
        if (wsCloseQueuedOrInFlight(this)) return rsReject(new TypeError("Failed to execute 'close' on 'WritableStream': Cannot close a closing or closed stream"));
        return wsClose(this);
      }
      getWriter() { checkBrand(this, B_WS); return new WritableStreamDefaultWriter(this); }
    }
    tag(WritableStream, 'WritableStream');
    def(g, 'WritableStream', WritableStream);

    // ---- TransformStream and its default controller
    function tsSetBackpressure(s, bp) {
      if (s._bpChange) dResolve(s._bpChange, undefined);
      s._bpChange = dNew();
      s._backpressure = bp;
    }
    function tsUnblockWrite(s) { if (s._backpressure) tsSetBackpressure(s, false); }
    function tsErrorWritable(s, e) {
      wcErrorIfNeeded(s._writable._controller, e);
      tsUnblockWrite(s);
    }
    function tsError(s, e) {
      rcError(s._rc, e);
      tsErrorWritable(s, e);
    }
    function tsEnqueue(c, chunk) {
      var s = c._stream, rc = s._rc;
      if (!rcCanCloseOrEnqueue(rc)) throw new TypeError('Failed to execute \'enqueue\' on \'TransformStreamDefaultController\': The readable side is not in a state that permits enqueue');
      try { rcEnqueue(rc, chunk); } catch (e) {
        tsErrorWritable(s, e);
        throw s._readable._storedError;
      }
      if (!shouldCallPull(rc) !== s._backpressure) tsSetBackpressure(s, true);
    }
    function tsPerformTransform(c, chunk) {
      var s = c._stream, p;
      try {
        if (c._transform) p = PROMISE_RESOLVE(native.callAs(c._t, c._transform, c._transformer, chunk, c));
        else { tsEnqueue(c, chunk); p = PROMISE_RESOLVE(undefined); }
      } catch (e) { p = PROMISE_REJECT(e); }
      return PROMISE_THEN(p, undefined, function (e) { tsError(s, e); throw e; });
    }
    function tsSinkWrite(s, chunk) {
      var c = s._controller;
      if (s._backpressure) {
        return PROMISE_THEN(s._bpChange.promise, function () {
          if (s._writable._state === 'erroring') throw s._writable._storedError;
          return tsPerformTransform(c, chunk);
        });
      }
      return tsPerformTransform(c, chunk);
    }
    function tsCallAlgorithm(c, f, arg) {
      try { return PROMISE_RESOLVE(f ? native.callAs(c._t, f, c._transformer, arg) : undefined); } catch (e) { return PROMISE_REJECT(e); }
    }
    function tsSinkClose(s) {
      var c = s._controller, rs = s._readable, d;
      if (c._finish) return c._finish.promise;
      d = c._finish = dNew();
      PROMISE_THEN(tsCallAlgorithm(c, c._flush, c), function () {
        if (rs._state === 'errored') dReject(d, rs._storedError);
        else { rcClose(s._rc); dResolve(d, undefined); }
      }, function (e) {
        rcError(s._rc, e);
        dReject(d, e);
      });
      return d.promise;
    }
    function tsSinkAbort(s, reason) {
      var c = s._controller, rs = s._readable, d;
      if (c._finish) return c._finish.promise;
      d = c._finish = dNew();
      PROMISE_THEN(tsCallAlgorithm(c, c._cancel, reason), function () {
        if (rs._state === 'errored') dReject(d, rs._storedError);
        else { rcError(s._rc, reason); dResolve(d, undefined); }
      }, function (e) {
        rcError(s._rc, e);
        dReject(d, e);
      });
      return d.promise;
    }
    function tsSourceCancel(s, reason) {
      var c = s._controller, ws = s._writable, d;
      if (c._finish) return c._finish.promise;
      d = c._finish = dNew();
      PROMISE_THEN(tsCallAlgorithm(c, c._cancel, reason), function () {
        if (ws._state === 'errored') dReject(d, ws._storedError);
        else { wcErrorIfNeeded(ws._controller, reason); tsUnblockWrite(s); dResolve(d, undefined); }
      }, function (e) {
        wcErrorIfNeeded(ws._controller, e);
        tsUnblockWrite(s);
        dReject(d, e);
      });
      return d.promise;
    }

    class TransformStreamDefaultController {
      constructor(token = undefined, stream) {
        if (token !== TOKEN) throw new TypeError('Illegal constructor');
        BRAND_PLATFORM(this, 'TransformStreamDefaultController');
        hidden(this, '_stream', stream);
        hidden(this, '_transformer', undefined);
        hidden(this, '_t', undefined);
        hidden(this, '_transform', undefined);
        hidden(this, '_flush', undefined);
        hidden(this, '_cancel', undefined);
        hidden(this, '_finish', null);
        brand(this, B_TS_CONTROLLER);
      }
      get desiredSize() { checkBrand(this, B_TS_CONTROLLER); return desiredSize(this._stream._rc); }
      enqueue(chunk = undefined) { checkBrand(this, B_TS_CONTROLLER); tsEnqueue(this, chunk); }
      error(e = undefined) { checkBrand(this, B_TS_CONTROLLER); tsError(this._stream, e); }
      terminate() {
        var s;
        checkBrand(this, B_TS_CONTROLLER);
        s = this._stream;
        rcClose(s._rc);
        tsErrorWritable(s, new TypeError('TransformStream terminated'));
      }
    }
    tag(TransformStreamDefaultController, 'TransformStreamDefaultController');
    def(g, 'TransformStreamDefaultController', TransformStreamDefaultController);

    class TransformStream {
      constructor(transformer = undefined, writableStrategy, readableStrategy) {
        var obj = transformer === undefined || transformer === null ? {} : transformer, self = this, by, c, start, ws, rs, startD = dNew();
        if (typeof obj !== 'object' && typeof obj !== 'function') throw new TypeError("Failed to construct 'TransformStream': The transformer is not an object");
        if (obj.readableType !== undefined) throw new RangeError("Failed to construct 'TransformStream': Invalid readable type specified");
        if (obj.writableType !== undefined) throw new RangeError("Failed to construct 'TransformStream': Invalid writable type specified");
        start = sinkMethod(obj, 'start', 'TransformStream');
        ws = strategyOf(writableStrategy, 1, 'TransformStream');
        rs = strategyOf(readableStrategy, 0, 'TransformStream');
        by = native.incumbent();
        BRAND_PLATFORM(this, 'TransformStream');
        brand(this, B_TS);
        c = new TransformStreamDefaultController(TOKEN, this);
        c._transformer = obj;
        c._t = by;
        c._transform = sinkMethod(obj, 'transform', 'TransformStream');
        c._flush = sinkMethod(obj, 'flush', 'TransformStream');
        c._cancel = sinkMethod(obj, 'cancel', 'TransformStream');
        hidden(this, '_controller', c);
        hidden(this, '_backpressure', undefined);
        hidden(this, '_bpChange', null);
        hidden(this, '_rc', undefined);
        hidden(this, '_writable', new WritableStream({
          __proto__: null,
          start: function () { return startD.promise; },
          write: function (chunk) { return tsSinkWrite(self, chunk); },
          close: function () { return tsSinkClose(self); },
          abort: function (reason) { return tsSinkAbort(self, reason); }
        }, { __proto__: null, highWaterMark: ws.hwm, size: ws.size }));
        hidden(this, '_readable', new ReadableStream({
          __proto__: null,
          start: function (controller) { self._rc = controller; return startD.promise; },
          pull: function () { tsSetBackpressure(self, false); return self._bpChange.promise; },
          cancel: function (reason) { return tsSourceCancel(self, reason); }
        }, { __proto__: null, highWaterMark: rs.hwm, size: rs.size }));
        tsSetBackpressure(this, true);
        dResolve(startD, start ? native.callAs(by, start, obj, c) : undefined);
      }
      get readable() { checkBrand(this, B_TS); return this._readable; }
      get writable() { checkBrand(this, B_TS); return this._writable; }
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
    function rsPipe(source, dest, o) {
      var reader = new ReadableStreamDefaultReader(source), writer = new WritableStreamDefaultWriter(dest), d = dNew(), shuttingDown = false,
          currentWrite = PROMISE_RESOLVE(undefined), signal = o.signal, onAbort, rclosed = reader._closedPromise, wclosed = writer._closed.promise;
      source._disturbed = true;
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
        if (dest._state === 'writable' && !wsCloseQueuedOrInFlight(dest)) PROMISE_THEN(waitWrites(), function () { finalize(isError, error); });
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
        if (dest._state === 'writable' && !wsCloseQueuedOrInFlight(dest)) PROMISE_THEN(waitWrites(), rest);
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
            var state = dest._state;
            if (wsCloseQueuedOrInFlight(dest) || state === 'closed') return PROMISE_RESOLVE(undefined);
            if (state === 'errored') return rsReject(dest._storedError);
            return wsClose(dest);
          });
        } else shutdown(false);
      }
      function loop() {
        if (shuttingDown) return;
        PROMISE_THEN(writer._ready.promise, function () {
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
            if (!o.abort) actions.push(dest._state === 'writable' ? wsAbort(dest, e) : PROMISE_RESOLVE(undefined));
            if (!o.cancel) actions.push(source._state === 'readable' ? rsCancel(source, e) : PROMISE_RESOLVE(undefined));
            return pAll(actions);
          }, true, e);
        };
        if (signal.aborted) { onAbort(); return d.promise; }
        EVENT_TARGET_ADD(signal, 'abort', onAbort);
      }
      if (source._state === 'errored') sourceErrored(source._storedError);
      else PROMISE_THEN(rclosed, undefined, function (e) { if (!shuttingDown) sourceErrored(e); });
      if (dest._state === 'errored') destErrored(dest._storedError);
      else PROMISE_THEN(wclosed, undefined, function (e) { if (!shuttingDown) destErrored(e); });
      if (source._state === 'closed') sourceClosed();
      else PROMISE_THEN(rclosed, function () { if (!shuttingDown) sourceClosed(); }, noop);
      if (wsCloseQueuedOrInFlight(dest) || dest._state === 'closed') {
        var closing = new TypeError('the destination was closed while data was still to be piped into it');
        destErrored(closing);
      }
      if (!shuttingDown) loop();
      return d.promise;
    }
    def(ReadableStream.prototype, 'pipeTo', function pipeTo(destination, options = undefined) {
      var o;
      try {
        if (!(this instanceof ReadableStream)) throw new TypeError('Illegal invocation');
        if (!isBrand(destination, B_WS)) throw new TypeError("Failed to execute 'pipeTo' on 'ReadableStream': Parameter 1 is not of type 'WritableStream'.");
        o = pipeOptions(options, 'pipeTo');
        if (this.locked) throw new TypeError("Failed to execute 'pipeTo' on 'ReadableStream': Cannot pipe a locked stream");
        if (destination.locked) throw new TypeError("Failed to execute 'pipeTo' on 'ReadableStream': Cannot pipe to a locked stream");
      } catch (e) { return rsReject(e); }
      return rsPipe(this, destination, o);
    });
    def(ReadableStream.prototype, 'pipeThrough', function pipeThrough(transform, options = undefined) {
      var readable, writable, o;
      if (!(this instanceof ReadableStream)) throw new TypeError('Illegal invocation');
      if (transform === undefined || transform === null || (typeof transform !== 'object' && typeof transform !== 'function')) throw new TypeError("Failed to execute 'pipeThrough' on 'ReadableStream': The provided value is not of type 'ReadableWritablePair'");
      readable = transform.readable;
      writable = transform.writable;
      if (!(readable instanceof ReadableStream)) throw new TypeError("Failed to execute 'pipeThrough' on 'ReadableStream': Failed to read the 'readable' property from 'ReadableWritablePair': Failed to convert value to 'ReadableStream'.");
      if (!isBrand(writable, B_WS)) throw new TypeError("Failed to execute 'pipeThrough' on 'ReadableStream': Failed to read the 'writable' property from 'ReadableWritablePair': Failed to convert value to 'WritableStream'.");
      o = pipeOptions(options, 'pipeThrough');
      if (this.locked) throw new TypeError("Failed to execute 'pipeThrough' on 'ReadableStream': Cannot pipe a locked stream");
      if (writable.locked) throw new TypeError("Failed to execute 'pipeThrough' on 'ReadableStream': Cannot pipe to a locked stream");
      PROMISE_THEN(rsPipe(this, writable, o), undefined, noop);
      return readable;
    });

    // ---- tee and async iteration
    function lockedTypeError(who) {
      return new TypeError("Failed to execute '" + who + "' on 'ReadableStream': The stream is locked to a reader, and only one that is not locked can be read this way");
    }
    // Two branches that each get every chunk of the stream (the same objects); the stream is cancelled, with both reasons, when both are.
    function rsTee(stream) {
      if (stream._bytes) return bytes().tee(stream);
      var reader = new ReadableStreamDefaultReader(stream), reading = false, readAgain = false, canceled = [false, false],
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
        rcs[i] = branches[i]._controller;
      }
      branch(0);
      branch(1);
      PROMISE_THEN(reader._closedPromise, undefined, function (e) {
        rcError(rcs[0], e);
        rcError(rcs[1], e);
        settleCancel();
      });
      return [branches[0], branches[1]];
    }
    def(ReadableStream.prototype, 'tee', function tee() {
      if (!(this instanceof ReadableStream)) throw new TypeError('Illegal invocation');
      if (this._reader) throw lockedTypeError('tee');
      return rsTee(this);
    });

    // ---- The body of a Response made of a stream: net.js reads it through native.shared.streamBody
    var TA_LENGTH = UNCURRY(Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Uint8Array.prototype), 'length').get),
        TA_SET = UNCURRY(Uint8Array.prototype.set);
    // Reads every chunk of a stream (each a Uint8Array) and joins them into one new Uint8Array; a chunk of another kind errors the stream, and
    // a stream that is errored refuses with what it was errored with.
    function rsReadAllBytes(stream) {
      var reader, d = dNew(), chunks = [], total = 0, sync = false, more = false;
      try {
        reader = new ReadableStreamDefaultReader(stream);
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
          PROMISE_THEN(rsCancel(stream, e), undefined, noop);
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
    native.shared.streamBody = {
      __proto__: null,
      is: function (v) {
        // Judged by the stream's own slots, so that an object that only looks like one is not taken for one.
        var c, u;
        try {
          if (typeof v !== 'object' || v === null) return false;
          c = v._controller;
          if (c === undefined || c === null || typeof c !== 'object') return false;
          u = WEAK_MAP_GET(SOURCES, c);
          return u !== undefined && (u.stream === v || c._stream === v);
        } catch (x) {
          return false;
        }
      },
      unusable: function (s) { return !!s._reader || !!s._disturbed; },
      readAll: rsReadAllBytes,
      tee: function (s) { return rsTee(s); }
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
      result = st.preventCancel ? PROMISE_RESOLVE(undefined) : rsCancel(reader._stream, value);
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
      var options = arguments[0], preventCancel = false, it;
      if (!(this instanceof ReadableStream)) throw new TypeError('Illegal invocation');
      if (options !== undefined && options !== null) {
        if (typeof options !== 'object' && typeof options !== 'function') throw new TypeError("Failed to execute 'values' on 'ReadableStream': The provided value is not of type 'ReadableStreamIteratorOptions'.");
        preventCancel = !!options.preventCancel;
      }
      if (this._reader) throw lockedTypeError('values');
      it = OBJECT_CREATE(ITERATOR_PROTOTYPE);
      WEAK_MAP_SET(ITERATORS, it, { reader: new ReadableStreamDefaultReader(this), preventCancel: preventCancel, ongoing: null, finished: false });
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
    function byobRecord(stream) {
      var reader = { __proto__: null, _byob: true, _stream: stream, _requests: [], _closedResolve: undefined, _closedReject: undefined, _closedPromise: undefined };
      reader._closedPromise = new SAFE_PROMISE(function (resolve, reject) { reader._closedResolve = resolve; reader._closedReject = reject; });
      PROMISE_THEN(reader._closedPromise, undefined, noop);
      stream._reader = reader;
      if (stream._state === 'closed') reader._closedResolve(undefined);
      else if (stream._state === 'errored') reader._closedReject(stream._storedError);
      return reader;
    }
    native.streamsSupport({
      __proto__: null,
      Uint8Array: SAFE_UINT8,
      isStream: function (v) { return v instanceof ReadableStream; },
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
      defaultReader: function (stream) { return new ReadableStreamDefaultReader(stream); },
      byobRecord: byobRecord,
      byteStream: function (pull, cancel) { return new ReadableStream({ __proto__: null, type: 'bytes', pull: pull, cancel: cancel }); },
      numRequests: function (reader) { return reader._requests.length; },
      addRequest: function (reader, resolve, reject) { reader._requests.push({ resolve: resolve, reject: reject }); },
      fulfill: function (reader, value, done) { reader._requests.shift().resolve({ value: value, done: done }); }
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
              if (text.length > 0) tsEnqueue(controller, text);
            },
            flush: function (controller) {
              var text = DECODE(dec);
              if (text.length > 0) tsEnqueue(controller, text);
            }
          });
          WEAK_MAP_SET(DECODER_STATES, this, { dec: dec, ts: ts });
        }
        get encoding() { return DEC_ENCODING(stateOf(DECODER_STATES, this).dec); }
        get fatal() { return DEC_FATAL(stateOf(DECODER_STATES, this).dec); }
        get ignoreBOM() { return DEC_IGNORE_BOM(stateOf(DECODER_STATES, this).dec); }
        get readable() { return stateOf(DECODER_STATES, this).ts._readable; }
        get writable() { return stateOf(DECODER_STATES, this).ts._writable; }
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
              if (bytes.length > 0) tsEnqueue(controller, bytes);
            },
            flush: function (controller) {
              if (pending !== null) tsEnqueue(controller, new UINT8_ARRAY([0xEF, 0xBF, 0xBD]));
            }
          });
          WEAK_MAP_SET(ENCODER_STATES, this, { ts: ts });
        }
        get encoding() { stateOf(ENCODER_STATES, this); return 'utf-8'; }
        get readable() { return stateOf(ENCODER_STATES, this).ts._readable; }
        get writable() { return stateOf(ENCODER_STATES, this).ts._writable; }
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
            if (out !== undefined) tsEnqueue(controller, out);
          },
          flush: function (controller) {
            var out = native.zlibFlush(z);
            if (out !== undefined) tsEnqueue(controller, out);
          },
          cancel: function () { native.zlibEnd(z); }
        });
        WEAK_MAP_SET(ZLIB_STATES, self, ts);
      }
      function zlibOf(o) {
        var ts = WEAK_MAP_GET(ZLIB_STATES, o);
        if (!ts) throw new TypeError('Illegal invocation');
        return ts;
      }
      class CompressionStream {
        constructor(format) { zlibSetUp(this, arguments.length, format, 'CompressionStream', true); }
        get readable() { return zlibOf(this)._readable; }
        get writable() { return zlibOf(this)._writable; }
      }
      tag(CompressionStream, 'CompressionStream');
      def(g, 'CompressionStream', CompressionStream);
      class DecompressionStream {
        constructor(format) { zlibSetUp(this, arguments.length, format, 'DecompressionStream', false); }
        get readable() { return zlibOf(this)._readable; }
        get writable() { return zlibOf(this)._writable; }
      }
      tag(DecompressionStream, 'DecompressionStream');
      def(g, 'DecompressionStream', DecompressionStream);
    })();
  })();
