// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

(function (host) {
  // Prioritized task scheduling: the Scheduler object (Scheduler.postTask and Scheduler.yield), TaskController and TaskSignal.  The queue
  // of waiting tasks and their order against the timers are the engine's (bind/scheduler.c, bind/timer.c); this group
  // reads a call's options as Chromium does, queues the task, runs the page's function when its turn comes, and keeps
  // each TaskSignal's priority.  The source names no global and calls no method of a built-in prototype: the promises
  // and the abort signals' functions come in with host.support().
  //
  // The records are in one WeakMap for all the frames of a page: a signal of one frame's controller is read by
  // another's postTask, and a change of its priority reaches the tasks every frame queued with it.
  //
  // While a task's function runs, the engine holds the task's state ({ signal, priority }, priority null when it is the
  // signal's and follows it) and gives it to each microtask asked for meanwhile: so a yield after an await still knows
  // its task.
  var call = host.call;
  var create = host.create;
  var weakMapGet = host.weakMapGet;
  var weakMapSet = host.weakMapSet;
  var defineProperty = host.defineProperty;
  var TypeError = host.TypeError;
  var records = host.registry(new host.WeakMap());
  var support = host.support();
  var scheduler = null;
  // The number this frame's queue knows each signal's tasks by (bind/scheduler.c's groups; 0 is none).
  var groups = new host.WeakMap();
  var lastGroup = 0;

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

  function append(list, value) {
    defineProperty(list, list.length, { __proto__: null, value: value, writable: true, enumerable: true, configurable: true });
  }

  // The record of a signal or a controller of this group (kind), or a TypeError.
  function record(receiver, kind) {
    var found = call(weakMapGet, records, receiver);
    if (found === undefined || found.kind !== kind || support === undefined) throw new TypeError('Illegal invocation');
    return found;
  }

  // Keeps the record of a new TaskSignal.
  function keepSignal(signal, priority) {
    var kept = { __proto__: null, kind: 'signal', priority: priority, busy: false, followers: [], watchers: [] };
    call(weakMapSet, records, signal, kept);
    host.brand(signal, 'TaskSignal');
    return kept;
  }

  // The record of a value when it is a TaskSignal, or undefined.
  function signalRecord(value) {
    var found = call(weakMapGet, records, value);
    if (found === undefined || found.kind !== 'signal') return undefined;
    return found;
  }

  // The number this frame's queue gives the tasks that follow a signal's priority; its changes reach them.
  function groupOf(signal, kept) {
    var number = call(weakMapGet, groups, signal);
    if (number !== undefined) return number;
    lastGroup = lastGroup + 1;
    number = lastGroup;
    call(weakMapSet, groups, signal, number);
    append(kept.watchers, function (rank) { host.reprioritise(number, rank); });
    return number;
  }

  // Changes a signal's priority: its tasks, then its event, then the signals that follow it, one by one.
  function change(signal, kept, priority) {
    var previous = kept.priority;
    var i, follower;
    kept.priority = priority;
    for (i = 0; i < kept.watchers.length; i++) kept.watchers[i](RANKS[priority]);
    kept.busy = true;
    try {
      support.fire(signal, host.priorityEvent({ __proto__: null, previousPriority: previous }));
    } finally {
      kept.busy = false;
    }
    for (i = 0; i < kept.followers.length; i++) {
      follower = kept.followers[i];
      change(follower, signalRecord(follower), priority);
    }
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

  // Runs an entry whose turn has come: the page's function and then the promise, or (a continuation, which has no
  // function: undefined) the promise alone.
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
    if (callback === undefined) {
      unlisten(entry);
      entry.resolve(undefined);
      return;
    }
    try {
      host.setState(entry.state);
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

  // Queues an entry in the queue: with the priority a signal it follows has now.
  function enqueue(entry, run) {
    var rank = entry.rank;
    if (entry.follows !== undefined) rank = RANKS[entry.follows.priority] + entry.step;
    host.enqueue(run, rank, entry.group);
  }

  // Queues an entry: at once, or after its delay.
  function queueEntry(entry, delay) {
    var run = function () { runEntry(entry); };
    if (delay > 0) {
      support.later(function () {
        if (entry.callback !== null && host.active()) enqueue(entry, run);
      }, delay);
      return;
    }
    enqueue(entry, run);
  }

  // Gives an entry the priority of its TaskSignal, whose changes it then follows.
  function follow(entry, signal, followed) {
    entry.follows = followed;
    entry.group = groupOf(signal, followed);
  }

  // Listens to an entry's signal, which ends it at once, and queues it.
  function submit(entry, delay) {
    var signal = entry.signal;
    if (signal !== undefined) {
      entry.onAbort = function () {
        entry.callback = null;
        entry.reject(support.reason(signal));
      };
      support.addAbort(signal, entry.onAbort);
    }
    queueEntry(entry, delay);
  }

  // postTask for the tasks of this group.
  function post(resolve, reject, given, callback, value) {
    var chosen, signal, entry, followed;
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
      rank: RANKS[chosen.priority === undefined ? 'user-visible' : chosen.priority],
      follows: undefined,
      group: 0,
      step: 0,
      state: { __proto__: null, signal: signal, priority: chosen.priority === undefined ? 'user-visible' : chosen.priority }
    };
    // Without a priority of its own the task has its TaskSignal's, and follows its changes.
    if (chosen.priority === undefined && signal !== undefined) {
      followed = signalRecord(signal);
      if (followed !== undefined) {
        follow(entry, signal, followed);
        entry.state.priority = null;
      }
    }
    submit(entry, chosen.delay);
  }

  // yield for this group: the rest of the script that called it, with its task's priority and signal, ahead of the
  // new tasks of that priority.
  function resume(resolve, reject) {
    var state, signal, priority, entry;
    if (!host.active()) throw host.domException('NotSupportedError', `${prefix('yield')}${support.detached}`);
    state = host.state();
    signal = state === undefined ? undefined : state.signal;
    if (signal !== undefined && support.aborted(signal)) {
      reject(support.reason(signal));
      return;
    }
    priority = state === undefined ? 'user-visible' : state.priority;
    entry = {
      __proto__: null,
      callback: undefined,
      by: undefined,
      signal: signal,
      onAbort: undefined,
      resolve: resolve,
      reject: reject,
      rank: RANKS[priority === null ? 'user-visible' : priority] + 1,
      follows: undefined,
      group: 0,
      step: 1,
      state: undefined
    };
    if (priority === null) follow(entry, signal, signalRecord(signal));
    submit(entry, 0);
  }

  // The signals of a WebIDL sequence<AbortSignal>.
  function signalsOf(value, told) {
    var method, iterator, step, item;
    var list = [];
    if (!isObject(value)) throw new TypeError(`${told}The provided value cannot be converted to a sequence.`);
    method = value[host.symbolIterator];
    if (typeof method !== 'function') throw new TypeError(`${told}The provided value cannot be converted to a sequence.`);
    iterator = call(method, value);
    for (;;) {
      step = iterator.next();
      if (!isObject(step)) throw new TypeError(`${told}Iterator result is not an object.`);
      if (step.done) break;
      item = step.value;
      if (!support.isSignal(item)) throw new TypeError(`${told}Failed to convert value to 'AbortSignal'.`);
      append(list, item);
    }
    return list;
  }

  // TaskSignal.any(signals, init): an AbortSignal.any that also has a priority, fixed or a TaskSignal's.
  function any(given, signals, init) {
    var told = "Failed to execute 'any' on 'TaskSignal': ";
    var list, member, priority, source, followed, signal;
    if (given < 1) throw new TypeError(`${told}1 argument required, but only 0 present.`);
    list = signalsOf(signals, told);
    priority = 'user-visible';
    if (init !== undefined && init !== null) {
      if (!isObject(init)) throw new TypeError(`${told}The provided value is not of type 'TaskSignalAnyInit'.`);
      member = init.priority;
      if (member !== undefined) {
        followed = signalRecord(member);
        if (followed !== undefined) source = member;
        else priority = priorityOf(member, `${told}Failed to read the 'priority' property from 'TaskSignalAnyInit': `);
      }
    }
    signal = support.any(list, host.prototype('TaskSignal'));
    if (source === undefined) {
      keepSignal(signal, priority);
      return signal;
    }
    keepSignal(signal, followed.priority);
    append(followed.followers, signal);
    return signal;
  }

  // What new TaskController(init) makes: the object is a controller of a new TaskSignal.
  function construct(object, init) {
    var told = "Failed to construct 'TaskController': ";
    var priority = 'user-visible';
    var member, signal;
    if (init !== undefined && init !== null) {
      if (!isObject(init)) throw new TypeError(`${told}The provided value is not of type 'TaskControllerInit'.`);
      member = init.priority;
      if (member !== undefined) priority = priorityOf(member, `${told}Failed to read the 'priority' property from 'TaskControllerInit': `);
    }
    signal = support.makeSignal(host.prototype('TaskSignal'));
    keepSignal(signal, priority);
    support.makeController(object, signal);
    call(weakMapSet, records, object, { __proto__: null, kind: 'controller', signal: signal });
    host.brand(object, 'TaskController');
  }

  // controller.setPriority(priority).
  function setPriority(receiver, given, value) {
    var told = "Failed to execute 'setPriority' on 'TaskController': ";
    var controller = record(receiver, 'controller');
    var priority, kept;
    if (given < 1) throw new TypeError(`${told}1 argument required, but only 0 present.`);
    priority = priorityOf(value, told);
    kept = signalRecord(controller.signal);
    if (kept.busy)
      throw host.domException('NotAllowedError', `${told}Cannot change priority when a prioritychange event is in progress.`);
    if (kept.priority === priority) return;
    change(controller.signal, kept, priority);
  }

  function getScheduler() {
    if (scheduler === null) {
      scheduler = create(host.prototype('Scheduler'));
      call(weakMapSet, records, scheduler, { __proto__: null, kind: 'scheduler', post: post, resume: resume });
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
      },
      yield: function (receiver) {
        return new support.Promise(function (resolve, reject) {
          need(receiver, 'yield').resume(resolve, reject);
        });
      }
    },
    TaskSignal: {
      // A TaskSignal is made by a TaskController or by TaskSignal.any only; the message is Chromium's.
      construct: function () {
        throw new TypeError("Failed to construct 'TaskSignal': Illegal constructor");
      },
      get_priority: function (receiver) { return record(receiver, 'signal').priority; },
      get_onprioritychange: function (receiver) {
        record(receiver, 'signal');
        return support.handlerGet(receiver);
      },
      set_onprioritychange: function (receiver, value) {
        record(receiver, 'signal');
        support.handlerSet(receiver, value);
      },
      static_any: function (signals, init) {
        return any(arguments.length, signals, init);
      }
    },
    TaskController: {
      construct: function (object, init) { construct(object, init); },
      setPriority: function (receiver, value) { setPriority(receiver, arguments.length - 1, value); }
    }
  };
})
