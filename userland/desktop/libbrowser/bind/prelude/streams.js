// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Streams and WebAssembly.Memory as far as a page can tell them apart from plain data: objects that cannot be cloned
  (function () {
    function stream(name) {
      var C = class { constructor() { } get locked() { return false; } };
      Object.defineProperty(C, 'name', { value: name });
      tag(C, name);
      if (typeof g[name] === 'undefined') def(g, name, C);
    }
    stream('ReadableStream');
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
