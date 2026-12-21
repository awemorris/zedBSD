// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- ReadableStream: the default stream, with its default reader and default controller (no byte streams, no piping)
  (function () {
    var TOKEN = {};
    // The underlying source of each controller: { source, pull, cancel, size, t: native.incumbent() of the script that made
    // the stream }; its methods run with the realm of that script as the incumbent (HTML's callback context).
    var SOURCES = new SAFE_WEAK_MAP();
    function noop() { }
    function rsReject(e) { return PROMISE_REJECT(e); }
    function rsClose(stream) {
      var reader = stream._reader, requests;
      stream._state = 'closed';
      if (reader) {
        requests = reader._requests;
        reader._requests = [];
        requests.forEach(function (r) { r.resolve({ value: undefined, done: true }); });
        reader._closedResolve(undefined);
      }
    }
    function rsError(stream, e) {
      var reader = stream._reader, requests, c = stream._controller;
      stream._state = 'errored';
      stream._storedError = e;
      c._queue = [];
      c._queueTotalSize = 0;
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
      try { result = PROMISE_RESOLVE(u.pull ? native.callAs(u.t, u.pull, u.source, c) : undefined); } catch (e) { c._pulling = false; c.error(e); return; }
      PROMISE_THEN(result, function () {
        c._pulling = false;
        if (c._pullAgain) { c._pullAgain = false; callPullIfNeeded(c); }
      }, function (e) { c.error(e); });
    }
    function rsCancel(stream, reason) {
      var c = stream._controller, u = WEAK_MAP_GET(SOURCES, c), result;
      stream._disturbed = true;
      if (stream._state === 'closed') return PROMISE_RESOLVE(undefined);
      if (stream._state === 'errored') return rsReject(stream._storedError);
      rsClose(stream);
      c._queue = [];
      c._queueTotalSize = 0;
      try { result = u.cancel ? native.callAs(u.t, u.cancel, u.source, reason) : undefined; } catch (e) { return rsReject(e); }
      return PROMISE_THEN(PROMISE_RESOLVE(result), function () { return undefined; });
    }
    function method(source, name) {
      var f = source[name];
      if (f !== undefined && typeof f !== 'function') throw new TypeError("Failed to construct 'ReadableStream': '" + name + "' must be a function");
      return f;
    }

    class ReadableStreamDefaultController {
      constructor(token, stream) {
        if (token !== TOKEN) throw new TypeError('Illegal constructor');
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
      enqueue(chunk) {
        var s = this._stream, u = WEAK_MAP_GET(SOURCES, this), request, size = 1;
        if (this._closeRequested || s._state !== 'readable') throw new TypeError('Failed to execute \'enqueue\' on \'ReadableStreamDefaultController\': Cannot enqueue a chunk into a closed or closing stream');
        if (s._reader && s._reader._requests.length > 0) {
          request = s._reader._requests.shift();
          request.resolve({ value: chunk, done: false });
        } else {
          try {
            if (u.size) size = Number(native.callAs(u.t, u.size, undefined, chunk));
            if (!isFinite(size) || size < 0) throw new RangeError('The return value of a queuing strategy\'s size function must be a finite, non-negative number');
          } catch (e) { this.error(e); throw e; }
          this._queue.push({ value: chunk, size: size });
          this._queueTotalSize += size;
        }
        callPullIfNeeded(this);
      }
      close() {
        var s = this._stream;
        if (this._closeRequested || s._state !== 'readable') throw new TypeError('Failed to execute \'close\' on \'ReadableStreamDefaultController\': The stream is not in a state that permits close');
        this._closeRequested = true;
        if (this._queue.length === 0) rsClose(s);
      }
      error(e) {
        if (this._stream._state === 'readable') rsError(this._stream, e);
      }
    }
    tag(ReadableStreamDefaultController, 'ReadableStreamDefaultController');
    def(g, 'ReadableStreamDefaultController', ReadableStreamDefaultController);

    class ReadableStreamDefaultReader {
      constructor(stream) {
        if (!(stream instanceof ReadableStream)) throw new TypeError("Failed to construct 'ReadableStreamDefaultReader': parameter 1 is not of type 'ReadableStream'");
        if (stream._reader) throw new TypeError("Failed to construct 'ReadableStreamDefaultReader': This stream has already been locked for exclusive reading by another reader");
        var self = this;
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
      read() {
        var s = this._stream, c, entry, reader = this;
        if (!s) return rsReject(new TypeError('This readable stream reader has been released and cannot be used to read from its previous owner stream'));
        s._disturbed = true;
        if (s._state === 'closed') return PROMISE_RESOLVE({ value: undefined, done: true });
        if (s._state === 'errored') return rsReject(s._storedError);
        c = s._controller;
        if (c._queue.length > 0) {
          entry = c._queue.shift();
          c._queueTotalSize -= entry.size;
          if (c._queueTotalSize < 0) c._queueTotalSize = 0;
          if (c._closeRequested && c._queue.length === 0) rsClose(s);
          else callPullIfNeeded(c);
          return PROMISE_RESOLVE({ value: entry.value, done: false });
        }
        return new SAFE_PROMISE(function (resolve, reject) {
          reader._requests.push({ resolve: resolve, reject: reject });
          callPullIfNeeded(c);
        });
      }
      releaseLock() {
        var s = this._stream, e, requests;
        if (!s) return;
        e = new TypeError('This readable stream reader has been released and cannot be used to monitor the stream\'s state');
        if (s._state === 'readable') this._closedReject(e);
        else { this._closedPromise = PROMISE_REJECT(e); PROMISE_THEN(this._closedPromise, undefined, noop); }
        requests = this._requests;
        this._requests = [];
        requests.forEach(function (r) { r.reject(e); });
        s._reader = null;
        this._stream = null;
      }
      cancel(reason) {
        if (!this._stream) return rsReject(new TypeError('This readable stream reader has been released and cannot be used to cancel its previous owner stream'));
        return rsCancel(this._stream, reason);
      }
    }
    tag(ReadableStreamDefaultReader, 'ReadableStreamDefaultReader');
    def(g, 'ReadableStreamDefaultReader', ReadableStreamDefaultReader);

    class ReadableStream {
      constructor(underlyingSource, strategy) {
        var source = underlyingSource === undefined || underlyingSource === null ? {} : underlyingSource, c, start, pull, cancel, hwm = 1, size, by;
        if (typeof source !== 'object' && typeof source !== 'function') throw new TypeError("Failed to construct 'ReadableStream': The underlying source is not an object");
        if (source.type !== undefined) throw new RangeError("Failed to construct 'ReadableStream': Invalid type is specified");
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
        hidden(this, '_state', 'readable');
        hidden(this, '_reader', null);
        hidden(this, '_disturbed', false);
        hidden(this, '_storedError', undefined);
        c = new ReadableStreamDefaultController(TOKEN, this);
        hidden(this, '_controller', c);
        c._hwm = hwm;
        WEAK_MAP_SET(SOURCES, c, { source: source, pull: pull, cancel: cancel, size: size, t: by });
        PROMISE_THEN(PROMISE_RESOLVE(start ? native.callAs(by, start, source, c) : undefined), function () {
          c._started = true;
          callPullIfNeeded(c);
        }, function (e) { c.error(e); });
      }
      get locked() { return this._reader !== null && this._reader !== undefined; }
      getReader(options) {
        var mode = options === undefined || options === null ? undefined : options.mode;
        if (mode !== undefined) throw new TypeError("Failed to execute 'getReader' on 'ReadableStream': This stream does not support the '" + String(mode) + "' reader mode");
        return new ReadableStreamDefaultReader(this);
      }
      cancel(reason) {
        if (this.locked) return rsReject(new TypeError("Failed to execute 'cancel' on 'ReadableStream': Cannot cancel a stream that already has a reader"));
        return rsCancel(this, reason);
      }
    }
    tag(ReadableStream, 'ReadableStream');
    def(g, 'ReadableStream', ReadableStream);
  })();
