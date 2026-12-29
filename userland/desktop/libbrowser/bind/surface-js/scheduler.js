// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // Prioritized task scheduling: the Scheduler object (Scheduler.postTask).  The queue of waiting tasks and their order
  // against the timers are the engine's (bind/scheduler.c, bind/timer.c); this group reads a call's options as
  // Chromium does, queues the task and runs the page's function when its turn comes.  The source names no global and
  // calls no method of a built-in prototype: the promises and the abort signals' functions come in with
  // host.support().
  var call = host.call;
  var create = host.create;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var TypeError = host.TypeError;
  var records = host.registry(new host.WeakMap());
  var support = host.support();
  var scheduler = null;

  // The rank of each priority (bind.h's BIND_TASK_RANK_ values).
  var RANKS = { __proto__: null, 'background': 0, 'user-visible': 2, 'user-blocking': 4 };

  // The largest unsigned long long a number holds exactly.
  var DELAY_MAX = 9007199254740991;

  function isObject(value) {
    return value !== null && (typeof value === 'object' || typeof value === 'function');
  }

  function prefix(op) {
    return `Failed to execute '${op}' on 'Scheduler': `;
  }

  // The record of a receiver that is a Scheduler, or a TypeError.
  function need(receiver, op) {
    var record = call(weakMapGet, records, receiver);
    if (record === undefined || record.kind !== 'scheduler' || support === undefined)
      throw new TypeError(`${prefix(op)}Illegal invocation`);
    return record;
  }

  // An [EnforceRange] unsigned long long, truncated toward zero.
  function delayOf(value) {
    var number = +value;
    var told = `${prefix('postTask')}Failed to read the 'delay' property from 'SchedulerPostTaskOptions': `;
    if (number !== number) throw new TypeError(`${told}Value is not of type 'unsigned long long'.`);
    if (number === 1 / 0 || number === -1 / 0) throw new TypeError(`${told}Value is infinite and not of type 'unsigned long long'.`);
    number = number - (number % 1);
    if (number < 0 || number > DELAY_MAX) throw new TypeError(`${told}Value is outside the 'unsigned long long' value range.`);
    return number;
  }

  // A TaskPriority.
  function priorityOf(value, told) {
    var text = `${value}`;
    if (RANKS[text] === undefined)
      throw new TypeError(`${told}The provided value '${text}' is not a valid enum value of type TaskPriority.`);
    return text;
  }

  // The members of SchedulerPostTaskOptions, read in this order, as Chromium does.
  function options(value) {
    var made = { __proto__: null, delay: 0, priority: undefined, signal: undefined };
    var member;
    if (value === undefined || value === null) return made;
    if (!isObject(value)) throw new TypeError(`${prefix('postTask')}The provided value is not of type 'SchedulerPostTaskOptions'.`);
    member = value.delay;
    if (member !== undefined) made.delay = delayOf(member);
    member = value.priority;
    if (member !== undefined)
      made.priority = priorityOf(member, `${prefix('postTask')}Failed to read the 'priority' property from 'SchedulerPostTaskOptions': `);
    member = value.signal;
    if (member !== undefined) {
      if (!support.isSignal(member))
        throw new TypeError(`${prefix('postTask')}Failed to read the 'signal' property from 'SchedulerPostTaskOptions': Failed to convert value to 'AbortSignal'.`);
      made.signal = member;
    }
    return made;
  }

  // Stops listening to the signal of a task that has ended.
  function unlisten(entry) {
    if (entry.onAbort === undefined) return;
    support.removeAbort(entry.signal, entry.onAbort);
    entry.onAbort = undefined;
  }

  // Runs a task whose turn has come: the page's function, then the promise.
  function runEntry(entry) {
    var callback = entry.callback;
    var value;
    if (callback === null) return;
    entry.callback = null;
    if (entry.signal !== undefined && support.aborted(entry.signal)) {
      unlisten(entry);
      entry.reject(support.reason(entry.signal));
      return;
    }
    try {
      value = support.callAs(entry.by, callback, undefined);
    } catch (error) {
      unlisten(entry);
      entry.reject(error);
      return;
    }
    // The signal is heard until the function has returned, so an abort inside its synchronous part counts.
    unlisten(entry);
    entry.resolve(value);
  }

  // Queues an entry: at once, or after its delay.
  function queueEntry(entry, delay) {
    var run = function () { runEntry(entry); };
    if (delay > 0) {
      support.later(function () {
        if (entry.callback !== null && host.active()) host.enqueue(run, entry.rank, 0);
      }, delay);
      return;
    }
    host.enqueue(run, entry.rank, 0);
  }

  // postTask for the tasks of this group.
  function post(resolve, reject, given, callback, value) {
    var chosen, signal, entry;
    if (given < 1) throw new TypeError(`${prefix('postTask')}1 argument required, but only ${given} present.`);
    if (typeof callback !== 'function') throw new TypeError(`${prefix('postTask')}parameter 1 is not of type 'Function'.`);
    chosen = options(value);
    if (!host.active()) throw host.domException('NotSupportedError', `${prefix('postTask')}${support.detached}`);
    signal = chosen.signal;
    if (signal !== undefined && support.aborted(signal)) {
      reject(support.reason(signal));
      return;
    }
    entry = {
      __proto__: null,
      callback: callback,
      by: support.incumbent(),
      signal: signal,
      onAbort: undefined,
      resolve: resolve,
      reject: reject,
      rank: RANKS[chosen.priority === undefined ? 'user-visible' : chosen.priority]
    };
    if (signal !== undefined) {
      entry.onAbort = function () {
        entry.callback = null;
        reject(support.reason(signal));
      };
      support.addAbort(signal, entry.onAbort);
    }
    queueEntry(entry, chosen.delay);
  }

  function getScheduler() {
    if (scheduler === null) {
      scheduler = create(host.prototype('Scheduler'));
      call(weakMapSet, records, scheduler, { __proto__: null, kind: 'scheduler', post: post });
      host.brand(scheduler, 'Scheduler');
    }
    return scheduler;
  }

  return {
    __scheduler: getScheduler,
    Scheduler: {
      // A Scheduler is not made by a page; the message is Chromium's.
      construct: function () {
        throw new TypeError("Failed to construct 'Scheduler': Illegal constructor");
      },
      postTask: function (receiver, callback, value) {
        var given = arguments.length - 1;
        return new support.Promise(function (resolve, reject) {
          need(receiver, 'postTask').post(resolve, reject, given, callback, value);
        });
      }
    }
  };
})
