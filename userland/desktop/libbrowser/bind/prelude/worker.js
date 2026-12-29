// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- Worker (dedicated workers)
  // The owner and its worker talk over a hidden pair of message ports, each end with a sink of its own: a message is
  // [0, value], and a note of the embedder's says that the worker ended or failed.
  // The workers this window made that may still run, by the number the embedder gave each (the map keeps each while it runs).
  var workers = new SAFE_MAP();
  function workerErrorEvent() { return new SAFE_EVENT('error', { __proto__: null, cancelable: true }); }
  // Lets go of a worker of this window: its end of the pair, and, when it may still run, the worker itself.
  function workerEnd(state, terminate) {
    if (state.ended) return;
    state.ended = true;
    if (state.port !== null) shut(state.port);
    if (terminate) native.workerTerminate(state.number);
    MAP_DELETE(workers, state.number);
  }
  // Fires a worker's error in a task of its own (when the constructor cannot say it itself).
  function workerFailed(worker) {
    SET_TIMEOUT(function () { EVENT_TARGET_DISPATCH(worker, workerErrorEvent()); }, 0);
  }
  // What a sink makes of a message of the pair's, dispatched at target.
  function workerMessage(target, data, ports) {
    if (data !== null && typeof data === 'object' && data[0] === 0)
      EVENT_TARGET_DISPATCH(target, new MESSAGE_EVENT('message', { __proto__: null, data: data[1], ports: ports }));
  }
  function workerMessageError(target) {
    EVENT_TARGET_DISPATCH(target, new MESSAGE_EVENT('messageerror', { __proto__: null }));
  }
  // The transfer list, as MessagePort.postMessage takes it (a list, or the options' transfer).
  function workerTransfer(transfer) {
    if (transfer !== null && typeof transfer === 'object' && typeof transfer[Symbol.iterator] !== 'function') return transfer.transfer;
    return transfer;
  }
  class Worker extends EventTarget {
    #state;
    constructor(url) {
      if (arguments.length === 0)
        throw new TypeError("Failed to construct 'Worker': 1 argument required, but only 0 present.");
      super();
      // The address is read before the worker is reserved: a toString that throws leaves nothing behind.
      var self = this, address = native.trustedString(url, SAFE_STRING(url), 'Worker constructor'), made = native.workerOpen(), state;
      state = { number: 0, stay: 0, port: null, ended: made === null };
      this.#state = state;
      if (made === null) { workerFailed(this); return; }
      state.number = made[0];
      state.stay = made[1];
      state.port = portAdopt(made[1]);
      stateOf(state.port).sink = {
        message: function (data, ports) { workerMessage(self, data, ports); },
        failed: function () { workerMessageError(self); },
        note: function (what) {
          if (what === 2) EVENT_TARGET_DISPATCH(self, workerErrorEvent());
          workerEnd(state, false);
        }
      };
      portStart(state.port);
      MAP_SET(workers, state.number, this);
      if (!native.workerStart(state.number, address)) {
        workerEnd(state, true);
        workerFailed(this);
      }
    }
    postMessage(value, transfer = undefined) {
      var state = this.#state;
      if (arguments.length === 0)
        throw new TypeError("Failed to execute 'postMessage' on 'Worker': 1 argument required, but only 0 present.");
      transfer = workerTransfer(transfer);
      if (state.ended) return;
      native.portPost(state.stay, [0, value], transfer, null, 'Worker');
    }
    terminate() {
      workerEnd(this.#state, true);
    }
  }
  ownHandler(Worker.prototype, 'message');
  ownHandler(Worker.prototype, 'messageerror');
  ownHandler(Worker.prototype, 'error');
  tag(Worker, 'Worker');
  if (native.workerShown()) def(g, 'Worker', Worker);
  // A worker's own global, when the embedder makes this window one: scope(end) takes its end of the pair and gives the
  // global its postMessage and close; open() lets the messages be delivered, after the worker's script.
  var workerScopePort = null;
  native.workerHooks({
    scope: function (id) {
      workerScopePort = portAdopt(id);
      // A worker's global has the font face set of its (unshown) document, which the worker's text is drawn with.
      windowValue('fonts', g.document.fonts);
      stateOf(workerScopePort).sink = {
        message: function (data, ports) { workerMessage(g, data, ports); },
        failed: function () { workerMessageError(g); },
        note: function () {}
      };
      def(g, 'postMessage', function postMessage(value, transfer = undefined) {
        if (arguments.length === 0)
          throw new TypeError("Failed to execute 'postMessage' on 'DedicatedWorkerGlobalScope': 1 argument required, but only 0 present.");
        native.portPost(id, [0, value], workerTransfer(transfer), null, 'DedicatedWorkerGlobalScope');
      });
      // What waits, and what comes later, is not delivered; the messages posted before the call still go.
      def(g, 'close', function close() { halted = true; native.workerClosing(); });
    },
    open: function () { if (workerScopePort !== null) portStart(workerScopePort); }
  });
