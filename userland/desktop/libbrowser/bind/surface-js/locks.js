// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // Web Locks: navigator.locks (LockManager) and the Lock a request's callback is given.  The registry of what is held
  // and waited for is the engine's (bind/locks.c, view/locks.c); this group checks a request's arguments as Chromium
  // does, keeps what a request's promise waits for, and runs the callback when the page hears that the lock was
  // granted.  The source names no global and calls no method of a built-in prototype: the promises and the abort
  // signals' functions come in with host.support().
  var call = host.call;
  var create = host.create;
  var defineProperty = host.defineProperty;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var records = host.registry(new host.WeakMap());
  var support = host.support();
  var manager = null;
  // The requests of this page the engine has not finished with, by number.
  var requests = { __proto__: null };

  // The negative numbers lockRequest and lockQuery say why not with.
  var QUOTA = -1;
  var SECURITY = -2;
  var MEMORY = -3;

  // The news a request hears of (bind.h).
  var GRANTED = 1;
  var STOLEN = 2;
  var EMPTY = 3;

  function isObject(value) {
    return value !== null && (typeof value === 'object' || typeof value === 'function');
  }

  function prefix(op) {
    return `Failed to execute '${op}' on 'LockManager': `;
  }

  // The DOMException of a refusal lockRequest or lockQuery gave.
  function refusal(op, code) {
    if (code === QUOTA)
      return host.domException('QuotaExceededError', `${prefix(op)}The name is too long or the page holds too many locks.`);
    if (code === SECURITY) return host.domException('SecurityError', `${prefix(op)}Access to the Locks API is denied in this context.`);
    if (code === MEMORY) return host.domException('UnknownError', `${prefix(op)}Out of memory.`);
    return host.domException('InvalidStateError', `${prefix(op)}The object's document is not fully active.`);
  }

  function append(list, value) {
    defineProperty(list, list.length, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
  }

  // A new object of an interface, with its record.
  function make(name, record) {
    var object = create(host.prototype(name));
    call(weakMapSet, records, object, record);
    host.brand(object, name);
    return object;
  }

  // The record of a receiver of the kind, or a TypeError.
  function need(receiver, kind) {
    var record = call(weakMapGet, records, receiver);
    if (record === undefined || record.kind !== kind || support === undefined) throw new TypeError('Illegal invocation');
    return record;
  }

  // The members of LockOptions, read in the order of their names, as WebIDL does.
  function options(value) {
    var made = { __proto__: null, ifAvailable: false, mode: 'exclusive', signal: undefined, steal: false };
    var member;
    if (value === undefined || value === null) return made;
    if (!isObject(value)) throw new TypeError(`${prefix('request')}The provided value is not of type 'LockOptions'.`);
    member = value.ifAvailable;
    if (member !== undefined) made.ifAvailable = !!member;
    member = value.mode;
    if (member !== undefined) {
      member = `${member}`;
      if (member !== 'shared' && member !== 'exclusive')
        throw new TypeError(`${prefix('request')}Failed to read the 'mode' property from 'LockOptions': The provided value '${member}' is not a valid enum value of type LockMode.`);
      made.mode = member;
    }
    member = value.signal;
    if (member !== undefined) {
      if (!support.isSignal(member))
        throw new TypeError(`${prefix('request')}Failed to read the 'signal' property from 'LockOptions': Failed to convert value to 'AbortSignal'.`);
      made.signal = member;
    }
    member = value.steal;
    if (member !== undefined) made.steal = !!member;
    return made;
  }

  // What the news of a request does.
  function hear(serial, kind) {
    var entry = requests[serial];
    if (entry === undefined) {
      // A request that was given up still holds what it was granted.
      if (kind === GRANTED) host.lockRelease(serial);
      return;
    }
    if (kind === STOLEN) {
      delete requests[serial];
      entry.reject(host.domException('AbortError', `Lock broken by another request with the 'steal' option.`));
      return;
    }
    if (entry.signal !== undefined) support.removeAbort(entry.signal, entry.onAbort);
    if (kind === EMPTY) {
      delete requests[serial];
      run(entry, null, function () {});
      return;
    }
    run(entry, make('Lock', { __proto__: null, kind: 'lock', name: entry.name, mode: entry.mode }), function () {
      delete requests[serial];
      host.lockRelease(serial);
    });
  }

  // Runs a request's callback with its lock; once what it gives settles, lets the lock go and settles the request.
  function run(entry, lock, release) {
    var waiting = new support.Promise(function (resolve) {
      resolve(support.callAs(entry.by, entry.callback, undefined, lock));
    });
    support.then(waiting, function (value) {
      release();
      entry.resolve(value);
    }, function (error) {
      release();
      entry.reject(error);
    });
  }

  function ask(record, resolve, reject, given, first, second, third) {
    var name, callback, chosen, serial, entry, flags;
    if (given < 2) throw new TypeError(`${prefix('request')}2 arguments required, but only ${given} present.`);
    name = `${first}`;
    callback = given === 2 ? second : third;
    chosen = options(given === 2 ? undefined : second);
    if (typeof callback !== 'function')
      throw new TypeError(`${prefix('request')}parameter ${given === 2 ? 2 : 3} is not of type 'Function'.`);
    if (name !== '' && name[0] === '-') throw host.domException('NotSupportedError', `${prefix('request')}Names cannot start with '-'.`);
    if (chosen.steal && chosen.ifAvailable)
      throw host.domException('NotSupportedError', `${prefix('request')}The 'steal' and 'ifAvailable' options cannot be used together.`);
    if (chosen.steal && chosen.mode !== 'exclusive')
      throw host.domException('NotSupportedError', `${prefix('request')}The 'steal' option may only be used with 'exclusive' locks.`);
    if (chosen.signal !== undefined && chosen.steal)
      throw host.domException('NotSupportedError', `${prefix('request')}The 'signal' and 'steal' options cannot be used together.`);
    if (chosen.signal !== undefined && chosen.ifAvailable)
      throw host.domException('NotSupportedError', `${prefix('request')}The 'signal' and 'ifAvailable' options cannot be used together.`);
    if (chosen.signal !== undefined && support.aborted(chosen.signal)) {
      reject(support.reason(chosen.signal));
      return;
    }
    flags = (chosen.ifAvailable ? 1 : 0) | (chosen.steal ? 2 : 0);
    entry = { __proto__: null, name: name, mode: chosen.mode, signal: chosen.signal, onAbort: undefined, callback: callback, by: support.incumbent(), resolve: resolve, reject: reject };
    serial = host.lockRequest(name, chosen.mode === 'shared' ? 0 : 1, flags);
    if (serial < 0) throw refusal('request', serial);
    requests[serial] = entry;
    if (chosen.signal !== undefined) {
      entry.onAbort = function () {
        if (requests[serial] === entry && host.lockAbort(serial)) {
          delete requests[serial];
          reject(support.reason(chosen.signal));
        }
      };
      support.addAbort(chosen.signal, entry.onAbort);
    }
  }

  function snapshot() {
    var held = [];
    var pending = [];
    var code = host.lockQuery(function (isHeld, mode, name, clientId) {
      append(isHeld ? held : pending, { clientId: clientId, mode: mode === 0 ? 'shared' : 'exclusive', name: name });
    });
    if (code < 0) throw refusal('query', code);
    return { held: held, pending: pending };
  }

  function getManager() {
    if (manager === null) {
      host.hook(hear);
      manager = make('LockManager', { __proto__: null, kind: 'manager', ask: ask, snapshot: snapshot });
    }
    return manager;
  }

  return {
    __manager: getManager,
    LockManager: {
      query: function (receiver) {
        return new support.Promise(function (resolve) {
          resolve(need(receiver, 'manager').snapshot());
        });
      },
      request: function (receiver, name, second, third) {
        var given = arguments.length - 1;
        return new support.Promise(function (resolve, reject) {
          var record = need(receiver, 'manager');
          record.ask(record, resolve, reject, given, name, second, third);
        });
      }
    },
    Lock: {
      get_name: function (receiver) { return need(receiver, 'lock').name; },
      get_mode: function (receiver) { return need(receiver, 'lock').mode; }
    }
  };
})
