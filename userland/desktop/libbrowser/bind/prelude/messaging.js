// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // ---- MessageChannel
  // The ports of this heap that stand for an end of a pair that crosses agents (the number of the end -> the port).
  var remotePorts = new SAFE_MAP();
  // A port's state is a record in a private field of the port, which a page can neither read nor write; stateOf gives the record
  // of a port (and throws for what is not a port), isPort tells a port from anything else without running the page's code.
  var stateOf, isPort;
  // The message event and what keeps the queues of the ports, taken before a page can replace them.
  var MESSAGE_EVENT = g.MessageEvent;
  var PORT_PUSH = UNCURRY(Array.prototype.push), PORT_SHIFT = UNCURRY(Array.prototype.shift),
      PORT_MAP_FOR_EACH = UNCURRY(Map.prototype.forEach), PORT_ITERATOR = Symbol.iterator;
  // Whether a value is the same as its copy: a primitive other than a symbol, which cannot be cloned.
  function isOwnCopy(x) {
    var type;
    if (x === null || x === undefined) return true;
    type = typeof x;
    return type === 'boolean' || type === 'number' || type === 'string' || type === 'bigint';
  }
  // Set by a worker's close(): the messages that wait are not delivered any more.
  var halted = false;
  // A port's messages wait in its queue until the port is started (start(), or an onmessage handler set), then
  // each is a task of its own.
  function portFlush(port) {
    var s = stateOf(port);
    if (halted || s.pending || !s.started || s.queue.length === 0) return;
    s.pending = true;
    SET_TIMEOUT(function () {
      var item, ev, left = s.queue.length;
      s.pending = false;
      // The messages that wait now are this task's; one posted meanwhile is left to the next task, so that a handler posting
      // again lets the timers and the rendering run in between.
      while (!halted && s.open && s.queue.length !== 0 && left-- > 0) {
        item = PORT_SHIFT(s.queue);
        // A note of the embedder's about the other end (a worker that ended or failed): only a port that has a sink of its own hears it.
        if (item.note) {
          if (s.sink !== null) s.sink.note(item.note);
          continue;
        }
        // A message that could not be written or read takes its place in the order as an error: a sink is told, and a page's port hears a messageerror.
        if (item.failed) {
          if (s.sink !== null) s.sink.failed();
          else fireOwn(port, new MESSAGE_EVENT('messageerror'), 'messageerror');
          continue;
        }
        // A port that stands for a worker's end hands the message to its sink rather than firing at itself (the sink throws nothing).
        if (s.sink !== null) {
          s.sink.message(item.data, item.ports);
          continue;
        }
        // The event takes the message's own list of ports as it is (the constructor would walk it with the page's iterator).
        ev = new MESSAGE_EVENT('message');
        native.initMessage(ev, 'message', false, false, item.data, '', '', null, item.ports);
        fireOwn(port, ev, 'message');
      }
      portFlush(port);
    }, 0);
  }
  // The port that stands for an end of a pair that crosses agents, made and claimed here.
  function portAdopt(id) {
    var p = new MessagePort(KEY), s = stateOf(p), next;
    // An end this heap already stands for is not claimed again, and a claim that fails leaves the port closed without a number.
    next = MAP_HAS(remotePorts, id) ? 0 : native.portClaim(id);
    if (!next) { s.open = false; return p; }
    s.id = id; s.next = next;
    MAP_SET(remotePorts, id, p);
    return p;
  }
  // Sets a port's message or messageerror handler to a function, in the record kept for that type (null before the first set),
  // and gives the record.  The handler is a listener of the event, put in the order of the listeners when it is first set.
  function portHandler(port, h, type, f) {
    if (h === null) h = { f: null, t: null, l: false };
    h.f = typeof f === 'function' ? f : null;
    h.t = h.f !== null ? native.incumbent() : null;
    if (h.f !== null && !h.l) {
      h.l = true;
      EVENT_TARGET_ADD(port, type, function (e) { if (typeof h.f === 'function') native.callAs(h.t, h.f, port, e); });
    }
    return h;
  }
  function portStart(port) {
    var s = stateOf(port);
    if (s.neutered) return;
    s.started = true;
    portFlush(port);
  }
  // Closes a port (and the end it is, when it crosses agents); the messages that wait in it let go of the ports they own.
  function shut(port) {
    var s = stateOf(port), queue = s.queue, early = s.early, i;
    if (s.neutered || !s.open) return;
    s.open = false; s.queue = []; s.early = null;
    if (s.id !== 0) { native.portClose(s.id); MAP_DELETE(remotePorts, s.id); }
    for (i = 0; i < queue.length; i++) dropItem(queue[i]);
    if (early !== null) PORT_MAP_FOR_EACH(early, dropItem);
  }
  // A message that is not delivered closes the ports it owns (those made for it when it arrived from another agent).
  function dropItem(item) {
    var i;
    if (item.own) for (i = 0; i < item.ports.length; i++) shut(item.ports[i]);
  }
  // A message that waited in a port that is carried goes to the end's next home under its number; one that could not be written there is a gap that is filled, and its ports are closed.
  function requeue(end, item) {
    var written = false;
    try { written = native.portRequeue(end, item.seq, item.data, item.ports, item.failed === true); } catch (e) {
      try { native.portRequeue(end, item.seq, undefined, undefined, true); } catch (e2) { /* the end is gone */ }
    }
    if (!written) dropItem(item);
  }
  // The port's other end went to another agent: this port is the end the embedder keeps under that number, at home here.
  function portGoRemote(port, id) {
    var s = stateOf(port), next, queue = s.queue, i;
    s.id = id; s.peer = null;
    MAP_SET(remotePorts, id, port);
    next = native.portClaim(id);
    if (!next) { s.open = false; MAP_DELETE(remotePorts, id); return; }
    // What waited here was numbered when the pair was opened: the numbers just before the one the registry hands out next.
    for (i = 0; i < queue.length; i++) queue[i].seq = next - queue.length + i;
    s.next = next;
  }
  // The port is carried in a message to another agent: its number there, and it is no more.
  function portExport(port) {
    var s = stateOf(port), move = s.id, ids = null, peer = s.peer, ps = peer !== null ? stateOf(peer) : null,
        queued = s.queue, early = s.early, next = s.next, i;
    // A port that was carried already (its writer ran the page's code since) cannot be carried again.
    if (s.neutered) throw new SAFE_DOM_EXCEPTION('A MessagePort could not be cloned because it was detached.', 'DataCloneError');
    // A pair that does not cross agents yet is opened first (nothing has changed when that throws).
    if (move === 0) ids = native.portOpen(ps !== null && ps.open ? ps.queue.length : 0);
    // The port is gone before anything below writes a message, which may run the page's code (that cannot carry it again).
    s.neutered = true; s.open = false; s.queue = []; s.early = null; s.id = 0; s.peer = null;
    if (ids === null) {
      // The next home receives the messages from the first that did not reach a handler; what waited here is sent again under its numbers.
      native.portMove(move, queued.length !== 0 ? queued[0].seq : next);
      MAP_DELETE(remotePorts, move);
      if (early !== null) PORT_MAP_FOR_EACH(early, function (item) { PORT_PUSH(queued, item); });
      for (i = 0; i < queued.length; i++) requeue(move, queued[i]);
    } else {
      if (ps !== null && ps.open) portGoRemote(peer, ids[0]); else native.portClose(ids[0]);
      move = ids[1];
      // What waited in this port goes on to its new home first.
      for (i = 0; i < queued.length; i++) {
        try {
          // A message that could not be read stays one that cannot be.
          if (queued[i].failed) native.portPost(move ^ 1, undefined, undefined, undefined, undefined, true);
          else native.portPost(move ^ 1, queued[i].data, queued[i].ports);
        } catch (e) { /* a message that cannot be sent is lost */ }
      }
    }
    return move;
  }
  class MessagePort extends EventTarget {
    #state;
    static {
      stateOf = function (port) { return port.#state; };
      isPort = function (x) { return x !== null && typeof x === 'object' && #state in x; };
    }
    constructor(key = undefined) {
      if (key !== KEY) throw new TypeError('Illegal constructor');
      super();
      // peer: the other port of the pair (null once it crosses agents); id: the number of the end this port is, once it crosses agents
      // (0: its pair is in this heap); neutered: whether it was transferred; next: the number of the next message of the end to put in
      // the queue; early: the messages that arrived before it (number -> message); handler and errorHandler: the onmessage and
      // onmessageerror handlers, { f: the function, t: native.incumbent() of the script that set it, l: whether the listener is put };
      // sink: what a hidden port of a worker
      // hands its messages to, { message(data, ports), failed(), note(what) }, or null for a port of the page's.
      this.#state = {
        peer: null, open: true, started: false, pending: false, queue: [], id: 0, neutered: false,
        next: 1, early: null, handler: null, errorHandler: null, sink: null
      };
    }
    get onmessage() { var h = this.#state.handler; return h ? h.f : null; }
    set onmessage(f) {
      var s = this.#state;
      s.handler = portHandler(this, s.handler, 'message', f);
      portStart(this);
    }
    get onmessageerror() { var h = this.#state.errorHandler; return h ? h.f : null; }
    // Unlike onmessage, this does not start the port.
    set onmessageerror(f) {
      var s = this.#state;
      s.errorHandler = portHandler(this, s.errorHandler, 'messageerror', f);
    }
    postMessage(data, transfer = undefined) {
      var s = this.#state, ports = [], own = false, failed = false, peer = s.peer, doomed = false, copied, item, i;
      if (arguments.length === 0)
        throw new TypeError("Failed to execute 'postMessage' on 'MessagePort': 1 argument required, but only 0 present.");
      // The transfer list (an array, or the options' transfer).
      if (transfer !== null && typeof transfer === 'object' && typeof transfer[PORT_ITERATOR] !== 'function') transfer = transfer.transfer;
      // A port that was transferred, or closed, sends nothing.
      if (s.neutered || !s.open) return;
      if (s.id === 0) {
        if (transfer) for (i of transfer) if (i !== null && typeof i === 'object') PORT_PUSH(ports, i);
        transfer = ports;
        // A message that transfers the port it goes to goes nowhere.
        for (i = 0; i < ports.length; i++) if (ports[i] === peer) doomed = true;
        // A message is copied as it is sent, so what either side changes afterwards is not seen by the other; a primitive with
        // nothing transferred is its own copy.  One the copy cannot carry (null) goes as it is, and the page keeps its buffers.
        if (ports.length !== 0 || !isOwnCopy(data)) {
          copied = native.portCopy(data, ports.length !== 0 ? ports : null, this);
          if (copied === undefined) return;
          // A message that was written and cannot be read back arrives as a messageerror, with no value and no port.
          if (copied === false) { data = null; transfer = []; failed = true; }
          else if (copied !== null) { data = copied[0]; transfer = copied[1]; own = true; }
        }
        // The ports made for a message that goes nowhere are closed.
        if (doomed) { dropItem({ ports: transfer, own: own }); return; }
      }
      // An end of a pair that crosses agents (which the copy may have made of this port) sends over the embedder's registry.
      if (s.id !== 0) {
        if (failed) native.portPost(s.id, undefined, undefined, undefined, undefined, true);
        else native.portPost(s.id, data, transfer, this);
        return;
      }
      item = { data: data, ports: transfer, own: own, failed: failed };
      // A port that was closed receives nothing, so the ports made for the message are closed.
      if (!s.peer || (own && !stateOf(s.peer).open)) { dropItem(item); return; }
      PORT_PUSH(stateOf(s.peer).queue, item);
      portFlush(s.peer);
    }
    start() { portStart(this); }
    close() { shut(this); }
  }
  // ---- The picture of a transferred OffscreenCanvas with a placeholder: it goes back over a port its message carried.
  // The canvas element's end of the pair takes each picture and answers at its page's next frame; the OffscreenCanvas's
  // end sends the next only after that answer, so that pictures do not pile up and the last one always comes.
  var CANVAS_PORTS = new SAFE_WEAK_MAP();
  var PORT_SEND = UNCURRY(MessagePort.prototype.postMessage);
  // The canvas element's end: a picture is put on the canvas, and the answer follows the page's next frame.
  function canvasShows(port, canvas) {
    stateOf(port).sink = {
      message: function (data) {
        try { native.canvasPut(canvas, data[2], data[0], data[1], data[3]); } catch (e) { /* the canvas keeps its picture */ }
        REQUEST_ANIMATION_FRAME(function () { try { PORT_SEND(port, 1); } catch (e) { /* the other end is gone */ } });
      },
      failed: function () {},
      note: function () {}
    };
    portStart(port);
  }
  // The port an OffscreenCanvas's picture comes back over, to go with its transfer; null for one with no placeholder.
  function carryCanvas(offscreen) {
    var kind = native.canvasPlaced(offscreen), entry = WEAK_MAP_GET(CANVAS_PORTS, offscreen), a, b;
    if (kind === 0) return null;
    if (entry !== undefined) return entry.port;
    if (kind !== 1) return null;
    a = new MessagePort(KEY); b = new MessagePort(KEY);
    stateOf(a).peer = b; stateOf(b).peer = a;
    canvasShows(a, native.canvasElement(offscreen));
    // Kept until the transfer goes through, so that a message that fails leaves the pair for the next.
    WEAK_MAP_SET(CANVAS_PORTS, offscreen, { port: b, busy: false, again: false });
    return b;
  }
  // An OffscreenCanvas that arrived with its port sends its pictures over it.
  function adoptCanvas(offscreen, port) {
    var entry = { port: port, busy: false, again: false };
    native.canvasAway(offscreen);
    stateOf(port).sink = {
      message: function () {
        entry.busy = false;
        if (entry.again) { entry.again = false; native.canvasNote(offscreen); }
      },
      failed: function () {},
      note: function () {}
    };
    portStart(port);
    WEAK_MAP_SET(CANVAS_PORTS, offscreen, entry);
  }
  // A rendering update's delivery: false when the last picture is not taken yet, so that the browser keeps this one.
  native.setCanvasHook(function (offscreen) {
    var entry = WEAK_MAP_GET(CANVAS_PORTS, offscreen), picture;
    if (entry === undefined) return true;
    if (entry.busy) { entry.again = true; return false; }
    picture = native.canvasPicture(offscreen);
    if (picture === null) return true;
    try {
      PORT_SEND(entry.port, picture, picture[2] === null ? [] : [picture[2]]);
      entry.busy = true;
    } catch (e) { /* the canvas element is gone */ }
    return true;
  });
  native.portHooks({
    carryCanvas: carryCanvas,
    adoptCanvas: adoptCanvas,
    kind: function (x) {
      if (!isPort(x)) return 0;
      return stateOf(x).neutered ? 2 : 1;
    },
    carry: function (p) { return portExport(p); },
    adopt: function (id) { return portAdopt(id); },
    // A message of the end under its number: the messages are put in the queue in the order of their numbers, whichever way they came.
    // note is 0 for a message, or what a tape of the embedder's note says (1: the other end's worker ended, 2: it failed).
    receive: function (id, seq, data, ports, failed, note = 0) {
      var port = MAP_GET(remotePorts, id), item = { seq: seq, data: data, ports: ports || [], failed: failed === true, own: true, note: note }, s;
      if (!port) { dropItem(item); return; }
      s = stateOf(port);
      if (!s.open || seq < s.next) { dropItem(item); return; }
      if (seq !== s.next) {
        if (s.early === null) s.early = new SAFE_MAP();
        if (MAP_HAS(s.early, seq)) dropItem(item); else MAP_SET(s.early, seq, item);
        return;
      }
      PORT_PUSH(s.queue, item);
      s.next++;
      while (s.early !== null && MAP_HAS(s.early, s.next)) {
        PORT_PUSH(s.queue, MAP_GET(s.early, s.next));
        MAP_DELETE(s.early, s.next);
        s.next++;
      }
      portFlush(port);
    }
  });
  var CHANNELS = new SAFE_WEAK_MAP();
  function portsOf(channel) {
    var pair = WEAK_MAP_GET(CHANNELS, channel);
    if (pair === undefined) throw new SAFE_TYPE_ERROR('Illegal invocation');
    return pair;
  }
  class MessageChannel {
    constructor() {
      var a = new MessagePort(KEY), b = new MessagePort(KEY);
      BRAND_PLATFORM(this, 'MessageChannel');
      stateOf(a).peer = b; stateOf(b).peer = a;
      WEAK_MAP_SET(CHANNELS, this, [a, b]);
    }
    get port1() { return portsOf(this)[0]; }
    get port2() { return portsOf(this)[1]; }
  }
  tag(MessagePort, 'MessagePort');
  tag(MessageChannel, 'MessageChannel');
  // The legacy initMessageEvent that browsers still give.
  if (MESSAGE_EVENT && !Object.getOwnPropertyDescriptor(MESSAGE_EVENT.prototype, 'initMessageEvent')) {
    var EVENT_TARGET = g.EventTarget, FREEZE_PORTS = Object.freeze;
    var failInit = function (what) { throw new SAFE_TYPE_ERROR("Failed to execute 'initMessageEvent' on 'MessageEvent': " + what); };
    def(MESSAGE_EVENT.prototype, 'initMessageEvent', function initMessageEvent(type, bubbles = false, cancelable = false, data = null,
        origin = '', lastEventId = '', source = null, ports = []) {
      var list = [], port;
      if (arguments.length === 0) failInit('1 argument required, but only 0 present.');
      type = `${type}`;
      origin = `${origin}`;
      lastEventId = `${lastEventId}`;
      if (source !== null && !(typeof source === 'object' && (isPort(source) || source instanceof EVENT_TARGET || source.window === source)))
        failInit("parameter 7 is not of type 'EventTarget'.");
      if (ports === null || typeof ports !== 'object') failInit('The provided value cannot be converted to a sequence.');
      for (port of ports) {
        if (!isPort(port)) failInit("Failed to convert value to 'MessagePort'.");
        PORT_PUSH(list, port);
      }
      native.initMessage(this, type, !!bubbles, !!cancelable, data, origin, lastEventId, source, FREEZE_PORTS(list));
    });
  }
  if (!g.MessageChannel) { def(g, 'MessagePort', MessagePort); def(g, 'MessageChannel', MessageChannel); }
  if (!g.requestIdleCallback) {
    // The deadline an idle callback is given: the end of its idle period, on the clock of performance.now(), and whether it
    // runs because its timeout passed.  Only the window makes one.
    var idleNow = PERFORMANCE_NOW || Date.now;
    // The timers of the idle callbacks that wait, by the callbacks' numbers, and the next number.
    var idleTimers = new SAFE_MAP(), idleNext = 1;
    class IdleDeadline {
      #end; #timedOut;
      constructor() {
        if (arguments[0] !== KEY) throw new TypeError("Failed to construct 'IdleDeadline': Illegal constructor");
        BRAND_PLATFORM(this, 'IdleDeadline');
        this.#end = arguments[1]; this.#timedOut = arguments[2];
      }
      get didTimeout() { if (!(#end in this)) throw new TypeError('Illegal invocation'); return this.#timedOut; }
      timeRemaining() {
        if (!(#end in this)) throw new TypeError('Illegal invocation');
        var left = this.#end - idleNow();
        return left > 0 ? left : 0;
      }
    }
    // The members of an interface are enumerable, unlike those of a class.
    REFLECT_DEFINE_PROPERTY(IdleDeadline.prototype, 'didTimeout', { __proto__: null, enumerable: true });
    REFLECT_DEFINE_PROPERTY(IdleDeadline.prototype, 'timeRemaining', { __proto__: null, enumerable: true });
    tag(IdleDeadline, 'IdleDeadline');
    def(g, 'IdleDeadline', IdleDeadline);
    // The arguments are converted as Web IDL converts them (a Function, then an IdleRequestOptions dictionary whose timeout
    // is an unsigned long), so a call with a wrong one throws at once instead of failing later in the timer.
    def(g, 'requestIdleCallback', function requestIdleCallback(f) {
      var failed = "Failed to execute 'requestIdleCallback' on 'Window': ", options = arguments[1];
      if (arguments.length < 1) throw new TypeError(failed + '1 argument required, but only 0 present.');
      if (typeof f !== 'function') throw new TypeError(failed + "parameter 1 is not of type 'Function'.");
      if (options !== undefined && options !== null) {
        if (typeof options !== 'object' && typeof options !== 'function') throw new TypeError(failed + "The provided value is not of type 'IdleRequestOptions'.");
        var timeout = options.timeout;
        if (timeout !== undefined) +timeout;
      }
      // The callback's number is one of the idle callbacks' own (not a timer's), and the timer it waits on is the browser's own.
      // It is a page's work: while the window is not seen, it waits as the page's timers do.
      var t = native.incumbent(), id = idleNext++;
      MAP_SET(idleTimers, id, SET_PAGE_TIMEOUT(function () {
        MAP_DELETE(idleTimers, id);
        native.callAs(t, f, undefined, new IdleDeadline(KEY, idleNow() + 10, false));
      }, 1));
      return id;
    });
    def(g, 'cancelIdleCallback', function cancelIdleCallback(id) {
      if (arguments.length < 1) throw new TypeError("Failed to execute 'cancelIdleCallback' on 'Window': 1 argument required, but only 0 present.");
      // The number is converted as Web IDL converts an unsigned long.
      var key = id >>> 0, timer = MAP_GET(idleTimers, key);
      if (timer === undefined) return;
      MAP_DELETE(idleTimers, key);
      native.clearOwnTimer(timer);
    });
  }
