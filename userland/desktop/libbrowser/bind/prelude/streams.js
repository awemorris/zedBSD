// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- ReadableStream: the default stream, with its default reader and default controller (no byte streams, no piping)
  (function () {
    var TOKEN = {};
    function noop() { }
    function rsReject(e) { return Promise.reject(e); }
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
      var result;
      if (!shouldCallPull(c)) return;
      if (c._pulling) { c._pullAgain = true; return; }
      c._pulling = true;
      try { result = Promise.resolve(c._pull ? c._pull.call(c._source, c) : undefined); } catch (e) { c._pulling = false; c.error(e); return; }
      result.then(function () {
        c._pulling = false;
        if (c._pullAgain) { c._pullAgain = false; callPullIfNeeded(c); }
      }, function (e) { c.error(e); });
    }
    function rsCancel(stream, reason) {
      var c = stream._controller, result;
      stream._disturbed = true;
      if (stream._state === 'closed') return Promise.resolve(undefined);
      if (stream._state === 'errored') return rsReject(stream._storedError);
      rsClose(stream);
      c._queue = [];
      c._queueTotalSize = 0;
      try { result = c._cancel ? c._cancel.call(c._source, reason) : undefined; } catch (e) { return rsReject(e); }
      return Promise.resolve(result).then(function () { return undefined; });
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
        hidden(this, '_size', undefined);
        hidden(this, '_source', undefined);
        hidden(this, '_pull', undefined);
        hidden(this, '_cancel', undefined);
      }
      get desiredSize() { return desiredSize(this); }
      enqueue(chunk) {
        var s = this._stream, request, size = 1;
        if (this._closeRequested || s._state !== 'readable') throw new TypeError('Failed to execute \'enqueue\' on \'ReadableStreamDefaultController\': Cannot enqueue a chunk into a closed or closing stream');
        if (s._reader && s._reader._requests.length > 0) {
          request = s._reader._requests.shift();
          request.resolve({ value: chunk, done: false });
        } else {
          try {
            if (this._size) size = Number(this._size(chunk));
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
        hidden(this, '_closedPromise', new Promise(function (resolve, reject) { self._closedResolve = resolve; self._closedReject = reject; }));
        this._closedPromise.catch(noop);
        stream._reader = this;
        if (stream._state === 'closed') this._closedResolve(undefined);
        else if (stream._state === 'errored') this._closedReject(stream._storedError);
      }
      get closed() { return this._closedPromise; }
      read() {
        var s = this._stream, c, entry, reader = this;
        if (!s) return rsReject(new TypeError('This readable stream reader has been released and cannot be used to read from its previous owner stream'));
        s._disturbed = true;
        if (s._state === 'closed') return Promise.resolve({ value: undefined, done: true });
        if (s._state === 'errored') return rsReject(s._storedError);
        c = s._controller;
        if (c._queue.length > 0) {
          entry = c._queue.shift();
          c._queueTotalSize -= entry.size;
          if (c._queueTotalSize < 0) c._queueTotalSize = 0;
          if (c._closeRequested && c._queue.length === 0) rsClose(s);
          else callPullIfNeeded(c);
          return Promise.resolve({ value: entry.value, done: false });
        }
        return new Promise(function (resolve, reject) {
          reader._requests.push({ resolve: resolve, reject: reject });
          callPullIfNeeded(c);
        });
      }
      releaseLock() {
        var s = this._stream, e, requests;
        if (!s) return;
        e = new TypeError('This readable stream reader has been released and cannot be used to monitor the stream\'s state');
        if (s._state === 'readable') this._closedReject(e);
        else { this._closedPromise = Promise.reject(e); this._closedPromise.catch(noop); }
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
        var source = underlyingSource === undefined || underlyingSource === null ? {} : underlyingSource, c, start, hwm = 1, size;
        if (typeof source !== 'object' && typeof source !== 'function') throw new TypeError("Failed to construct 'ReadableStream': The underlying source is not an object");
        if (source.type !== undefined) throw new RangeError("Failed to construct 'ReadableStream': Invalid type is specified");
        if (strategy !== undefined && strategy !== null) {
          if (strategy.highWaterMark !== undefined) hwm = Number(strategy.highWaterMark);
          if (isNaN(hwm) || hwm < 0) throw new RangeError("Failed to construct 'ReadableStream': Invalid highWaterMark");
          size = strategy.size;
          if (size !== undefined && typeof size !== 'function') throw new TypeError("Failed to construct 'ReadableStream': The strategy's size is not a function");
        }
        start = method(source, 'start');
        hidden(this, '_state', 'readable');
        hidden(this, '_reader', null);
        hidden(this, '_disturbed', false);
        hidden(this, '_storedError', undefined);
        c = new ReadableStreamDefaultController(TOKEN, this);
        hidden(this, '_controller', c);
        c._hwm = hwm;
        c._size = size;
        c._source = source;
        c._pull = method(source, 'pull');
        c._cancel = method(source, 'cancel');
        Promise.resolve(start ? start.call(source, c) : undefined).then(function () {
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

  // ---- Streams and WebAssembly.Memory as far as a page can tell them apart from plain data: objects that cannot be cloned
  (function () {
    function stream(name) {
      var C = class { constructor() { } get locked() { return false; } };
      Object.defineProperty(C, 'name', { value: name });
      tag(C, name);
      if (typeof g[name] === 'undefined') def(g, name, C);
    }
    stream('WritableStream');
    stream('TransformStream');
    if (typeof g.WebAssembly === 'undefined') {
      class SharedBuffer { constructor(length) { hidden(this, '_length', length); } get byteLength() { return this._length; } }
      tag(SharedBuffer, 'SharedArrayBuffer');
      class Memory {
        constructor(descriptor) {
          if (descriptor === null || typeof descriptor !== 'object') throw new TypeError("WebAssembly.Memory(): Argument 0 must be a memory descriptor");
          if (descriptor.initial === undefined) throw new TypeError("WebAssembly.Memory(): Property 'initial' is required");
          if (descriptor.shared && descriptor.maximum === undefined) throw new TypeError("WebAssembly.Memory(): If shared is true, maximum property should be defined.");
          hidden(this, '_shared', !!descriptor.shared);
          hidden(this, '_pages', Number(descriptor.initial));
          hidden(this, '_buffer', null);
        }
        get buffer() {
          if (!this._buffer) this._buffer = this._shared ? new SharedBuffer(this._pages * 65536) : new ArrayBuffer(this._pages * 65536);
          return this._buffer;
        }
      }
      tag(Memory, 'WebAssembly.Memory');
      var wasm = {};
      def(wasm, 'Memory', Memory);
      tag({ prototype: wasm }, 'WebAssembly');
      def(g, 'WebAssembly', wasm);
    }
  })();
