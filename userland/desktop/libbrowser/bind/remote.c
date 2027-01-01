/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Windows of other agents: the windows of a frame whose document is of
 * another origin than its parent's, which runs in a heap of its own on a
 * thread of its own (the embedder's, struct bind_remote_calls).
 *
 * A window of another agent is seen through a proxy of the caller's heap
 * (HTML's WindowProxy of a cross-origin window): postMessage, closed,
 * length, window, self, frames, parent, top, opener, location (whose href
 * may be set and which may be replaced), focus, blur and close; any other
 * access throws a SecurityError.  An iframe's proxy is kept by its element;
 * the top-level window of such a frame keeps those of its parent and top.
 * The top-level windows of two such frames of one page whose documents have
 * one origin are of one agent: each finds the other among the frames of its
 * parent or its top, and as the source of a message, as the window itself.
 *
 * A message is written out of the sender's heap as a tape of plain items
 * (the structured clone's serialization: primitives, Arrays with their
 * properties, plain objects, Map, Set, Date, RegExp, the wrappers of primitives, Errors,
 * ArrayBuffers and their views, the geometry types, references to an object met before), an
 * ArrayBuffer of the transfer list is copied and its sender's detached,
 * a MessagePort of the transfer list goes as the number of the end of a pair
 * the embedder keeps (the tape's head: how many, and their numbers, which the
 * sender's window makes itself of the ends it exported, never the writer's
 * script; the port is no more in the sender's heap) and anything else is a
 * DataCloneError.  A message between windows of one heap is written only when
 * it takes an ArrayBuffer away; one that holds an object HTML clones or
 * transfers and a tape has no kind for is left to go as it is, with nothing
 * taken from the sender.
 * The receiver's heap reads the tape back (the ports as ports of its own) as
 * a task of its own thread.
 *
 * The bytes of ArrayBuffers, views, Blobs, Files and ImageData are not items
 * of the script's: the writer puts an undefined item where a block of bytes
 * goes (it puts none anywhere else), and C puts the blocks in those places in
 * the order they were copied.  The tape's head is the number of ports and
 * their numbers.  A block is a copy outside every heap, made once by the
 * sender (the writer's tapeBytes), with one owner at a time: the window's list
 * of the running write, then the tape, then the buffer the receiver makes of it.
 * The sender's own memory is never handed over, even by a transfer: a native
 * may hold a buffer's address while it runs a page's code that transfers it,
 * and two threads would then touch and free the same bytes.  A message is read
 * once, so its reader takes the blocks (bind_remote_tape_take); history.state
 * is read many times, so its reader copies them (bind_remote_tape_read).
 *
 * The proxies and the tape's writer and reader are written in the page's
 * own language (remote_source), run in a window the first time it needs
 * them.
 */

#include "bind/canvas-offscreen.h"
#include "bind/canvas-placeholder.h"
#include "bind/internal.h"
#include "image/image.h"
#include "js/builtin.h"
#include "net/net.h"
#include "wasm/api.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most items one message's tape may have. */
#define REMOTE_TAPE_MAX		(1U << 22)

/* The most ends one message may carry. */
#define REMOTE_PORTS_MAX	4096U

/* The message of the SecurityError for touching a window of another origin. */
#define REMOTE_BLOCKED		"Blocked a frame from accessing a cross-origin frame."

/* What the sender's console says of a message a window of another view had no room for. */
#define REMOTE_DROPPED		"A message to another window was dropped: too many are waiting there."

static int remote_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_post(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_target_origin(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_navigate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_info(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_opener(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_opener_flag(struct bind_window *sender, int op, uint64_t number, int absent, vm_value *result);
static int remote_opener_act(struct vm_realm *realm, struct bind_window *sender, int op, uint64_t number);
static int remote_opener_url(struct vm_realm *realm, struct bind_window *sender, uint64_t number, vm_value part_value, vm_value *result);
static int remote_frame_at(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_self(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_parent(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_detach(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_detached(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_tape_bytes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_ports_cross(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int remote_blocked(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct bind_window *remote_local(struct bind_window *window, uint64_t number);
static struct bind_window *remote_child_owner(struct dom_element *element);
static int remote_write(struct vm_realm *caller, struct bind_window *window, const vm_value *args, unsigned count, struct bind_tape *tape, int *kept);
static int remote_make(struct bind_window *window, int kind, uint64_t frame, vm_value owner, vm_value *result);
static void remote_blocks_release(struct wb_vector *blocks);
static int remote_tape_array(struct vm_realm *realm, const struct bind_tape *tape, struct bind_tape *taken, vm_value *array);
static int remote_tape_held(struct vm_realm *realm, vm_value value, struct bind_tape_item *item);
static void remote_item_release(struct bind_tape_item *item);
static int remote_tape_object(struct vm_realm *realm, const struct bind_tape_item *item, vm_value *value);
static int remote_origin(struct bind_window *window, struct wb_buffer *origin);
static int remote_utf8(struct vm_realm *realm, vm_value value, struct wb_buffer *out);

/*
 * Captures the built-in constructors, methods and accessors of a realm before
 * any page script runs, so structuredClone and message serialization never
 * observe page-replaced prototypes.
 */
static const char remote_builtins_source[] =
	"(function (g) {\n"
	"  'use strict';\n"
	"  var U = g.Function.prototype.bind.bind(g.Function.prototype.call);\n"
	"  var desc = g.Object.getOwnPropertyDescriptor;\n"
	"  var taProto = g.Object.getPrototypeOf(g.Uint8Array.prototype);\n"
	"  function get(p, k) { var d = desc(p, k); return d && d.get ? U(d.get) : null; }\n"
	"  var views = { __proto__: null,\n"
	"    Int8Array: g.Int8Array, Uint8Array: g.Uint8Array, Uint8ClampedArray: g.Uint8ClampedArray,\n"
	"    Int16Array: g.Int16Array, Uint16Array: g.Uint16Array, Int32Array: g.Int32Array,\n"
	"    Uint32Array: g.Uint32Array, Float16Array: g.Float16Array, Float32Array: g.Float32Array,\n"
	"    Float64Array: g.Float64Array, BigInt64Array: g.BigInt64Array, BigUint64Array: g.BigUint64Array };\n"
	"  var errors = { __proto__: null,\n"
	"    Error: g.Error, EvalError: g.EvalError, RangeError: g.RangeError, ReferenceError: g.ReferenceError,\n"
	"    SyntaxError: g.SyntaxError, TypeError: g.TypeError, URIError: g.URIError };\n"
	"  return {\n"
	"    __proto__: null,\n"
	"    DOMException: g.DOMException, TypeError: g.TypeError, Error: g.Error, ERRORS: errors, VIEWS: views,\n"
	"    Object: g.Object, ObjectKeys: g.Object.keys, ObjectDefineProperty: g.Object.defineProperty,\n"
	"    ObjectGetPrototypeOf: g.Object.getPrototypeOf, ObjectCreate: g.Object.create, ObjectFreeze: g.Object.freeze,\n"
	"    hasOwn: U(g.Object.prototype.hasOwnProperty), ReflectApply: g.Reflect.apply, Proxy: g.Proxy,\n"
	"    Array: g.Array, ArrayFrom: g.Array.from, ArrayPush: U(g.Array.prototype.push),\n"
	"    ArrayIndexOf: U(g.Array.prototype.indexOf),\n"
	"    String: g.String, StringFromCharCode: g.String.fromCharCode,\n"
	"    BigInt: g.BigInt, Date: g.Date, RegExp: g.RegExp, Boolean: g.Boolean, Number: g.Number,\n"
	"    Map: g.Map, Set: g.Set, ArrayBuffer: g.ArrayBuffer, DataView: g.DataView,\n"
	"    Uint8Array: g.Uint8Array, Uint8ClampedArray: g.Uint8ClampedArray,\n"
	"    dateGetTime: U(g.Date.prototype.getTime),\n"
	"    reSource: get(g.RegExp.prototype, 'source'), reFlags: get(g.RegExp.prototype, 'flags'),\n"
	"    reExec: U(g.RegExp.prototype.exec),\n"
	"    boolValue: U(g.Boolean.prototype.valueOf), numValue: U(g.Number.prototype.valueOf),\n"
	"    strValue: U(g.String.prototype.valueOf), bigintValue: U(g.BigInt.prototype.valueOf),\n"
	"    bigintToString: U(g.BigInt.prototype.toString),\n"
	"    taTag: get(taProto, g.Symbol.toStringTag), taBuffer: get(taProto, 'buffer'),\n"
	"    taByteOffset: get(taProto, 'byteOffset'), taByteLength: get(taProto, 'byteLength'), taLength: get(taProto, 'length'),\n"
	"    dvBuffer: get(g.DataView.prototype, 'buffer'), dvByteOffset: get(g.DataView.prototype, 'byteOffset'),\n"
	"    dvByteLength: get(g.DataView.prototype, 'byteLength'),\n"
	"    abResizable: get(g.ArrayBuffer.prototype, 'resizable'), abMaxByteLength: get(g.ArrayBuffer.prototype, 'maxByteLength'),\n"
	"    taSet: U(taProto.set),\n"
	"    mapHas: U(g.Map.prototype.has), mapGet: U(g.Map.prototype.get), mapSet: U(g.Map.prototype.set),\n"
	"    mapForEach: U(g.Map.prototype.forEach), setAdd: U(g.Set.prototype.add), setForEach: U(g.Set.prototype.forEach),\n"
	"    mathFloor: g.Math.floor, mathTrunc: g.Math.trunc, isFinite: g.Number.isFinite,\n"
	"    symbolIterator: g.Symbol.iterator, symbolToPrimitive: g.Symbol.toPrimitive, symbolToStringTag: g.Symbol.toStringTag\n"
	"  };\n"
	"})";

/*
 * The remote prelude: a function of its natives, the global object and the
 * saved built-ins, which gives setRemote the proxy maker, the tape's writer
 * and its reader.  Split into two literals to stay under C string length limits.
 */
static const char remote_source_head[] =
	"(function (native, g, B) {\n"
	"  'use strict';\n"
	"  var blocked = native.blocked, push = B.ArrayPush, indexOf = B.ArrayIndexOf;\n"
	"  function fail(what) { return new B.DOMException(what + ' could not be cloned.', 'DataCloneError'); }\n"
	"  var CHILD = 0, PARENT = 1, TOP = 2, WINDOW = 3, OPENER = 5, known = {__proto__: null};\n"
	"  // The windows of other views, whose numbers count apart from those of frames.\n"
	"  var openers = {__proto__: null};\n"
	"  // The names of a location that read one part of the address, by their BIND_LOCATION_ numbers.\n"
	"  var PLACES = {__proto__: null, href: 0, origin: 1, protocol: 2, host: 3, hostname: 4, port: 5, pathname: 6, search: 7, hash: 8};\n"
	"  var brand = native.brand, NONE = 0, ARRAY = 1, DATE = 2, REGEXP = 3, BOOLEAN = 4, NUMBER = 5,\n"
	"    STRING = 6, BIGINT = 7, ERROR = 8, BUFFER = 9, TYPED = 10, DATA_VIEW = 11, MAP = 12, SET = 13, PLATFORM = 14, WEBASSEMBLY = 24;\n"
	"  var KEPT = {__proto__: null, ImageBitmap: true, OffscreenCanvas: true, CryptoKey: true,\n"
	"    ReadableStream: true, WritableStream: true, TransformStream: true};\n"
	"  var held = [];\n"
	"  // An ImageBitmap that is transferred is written and emptied instead of kept, so that the sender's is empty, and so is\n"
	"  // an OffscreenCanvas with a placeholder, whose picture then comes back over a port the message carries.  Where ports\n"
	"  // cannot cross, a message of this heap hands the placeholder over to the one read (held, in the order written).\n"
	"  var BIGINT_RE = /^-?[0-9]+$/, BIGINT_MAX = 1048576;\n"
	"  // Why an ImageBitmap or an OffscreenCanvas (as transferKind numbers it) cannot be transferred.\n"
	"  function refuseTransfer(kind, i, pre) {\n"
	"    if (kind === 3) throw new B.DOMException(pre + 'Value at index ' + i + ' is already detached.', 'DataCloneError');\n"
	"    if (kind === 4) throw new B.DOMException(pre + 'OffscreenCanvas at index ' + i + ' has a rendering context and cannot be transferred.', 'InvalidStateError');\n"
	"    if (kind === 5) throw new B.DOMException(pre + 'ImageBitmap at index ' + i + ' is not origin-clean and cannot be transferred.', 'DataCloneError');\n"
	"  }\n"
	"  // keep: the message may also go as it is, between windows of one heap; null says that it does, and nothing was taken.\n"
	"  // apart: the message goes to the window of another view, which takes no message port.\n"
	"  function write(value, transfer, source, what, keep, apart) {\n"
	"    if (keep) held.length = 0;\n"
	"    var tape = [], seen = new B.Map(), next = 0, list = [], ports = [], kept = false, moving = false, placed = [], i, t, kind, name;\n"
	"    var pre = \"Failed to execute 'postMessage' on '\" + (what || 'Window') + \"': \";\n"
	"    function fail(what) { return new B.DOMException(pre + what + ' could not be cloned.', 'DataCloneError'); }\n"
	"    // The bytes of a buffer or a view go to C, which copies them into a block of the message; the undefined this gives\n"
	"    // the tape marks where the block goes.\n"
	"    function bytes(b) { native.tapeBytes(b); return undefined; }\n"
	"    if (transfer !== undefined && transfer !== null) {\n"
	"      if (typeof transfer !== 'object' || typeof transfer[B.symbolIterator] !== 'function')\n"
	"        throw new B.TypeError(pre + 'The provided value cannot be converted to a sequence.');\n"
	"      list = B.ArrayFrom(transfer);\n"
	"    }\n"
	"    for (i = 0; i < list.length; i++) {\n"
	"      t = list[i];\n"
	"      kind = native.portKind(t);\n"
	"      if (kind !== 0) {\n"
	"        if (apart) throw new B.DOMException(pre + 'Message port at index ' + i + ' cannot be sent to this window.', 'DataCloneError');\n"
	"        if (t === source) throw new B.DOMException(pre + 'Port at index ' + i + ' contains the source port.', 'DataCloneError');\n"
	"        if (indexOf(list, t) !== i) throw new B.DOMException(pre + 'Message port at index ' + i + ' is a duplicate of an earlier port.', 'DataCloneError');\n"
	"        if (kind === 2) throw new B.DOMException(pre + 'Port at index ' + i + ' is already neutered.', 'DataCloneError');\n"
	"        push(ports, t);\n"
	"        continue;\n"
	"      }\n"
	"      name = native.platform(t);\n"
	"      if (name === 'ImageBitmap') moving = true;\n"
	"      if (name === 'OffscreenCanvas' && native.canvasPlaced(t) !== 0) {\n"
	"        if (apart) throw new B.DOMException(pre + 'Value at index ' + i + ' cannot be sent to this window.', 'DataCloneError');\n"
	"        moving = true; push(placed, t);\n"
	"      }\n"
	"      if (keep && KEPT[name] && name !== 'ImageBitmap' && indexOf(placed, t) < 0) {\n"
	"        if (indexOf(list, t) !== i) throw new B.DOMException(pre + 'Value at index ' + i + ' is a duplicate of an earlier value.', 'DataCloneError');\n"
	"        kept = true;\n"
	"        continue;\n"
	"      }\n"
	"      kind = native.transferKind(t);\n"
	"      if (kind !== 0) {\n"
	"        if (indexOf(list, t) !== i) throw new B.DOMException(pre + 'Value at index ' + i + ' is a duplicate of an earlier one.', 'DataCloneError');\n"
	"        refuseTransfer(kind, i, pre);\n"
	"        continue;\n"
	"      }\n"
	"      if (brand(t) !== BUFFER) throw new B.DOMException(pre + 'Value at index ' + i + ' does not have a transferable type.', 'DataCloneError');\n"
	"      if (indexOf(list, t) !== i) throw new B.DOMException(pre + 'ArrayBuffer at index ' + i + ' is a duplicate of an earlier ArrayBuffer.', 'DataCloneError');\n"
	"      if (native.detached(t)) throw new B.DOMException(pre + 'ArrayBuffer at index ' + i + ' is already detached.', 'DataCloneError');\n"
	"      if (native.held(t)) throw new B.TypeError(pre + 'ArrayBuffer at index ' + i + ' is not detachable and could not be transferred.');\n"
	"    }\n"
	"    // A view without frames of its own threads cannot carry a port to another agent, so a kept message that transfers only\n"
	"    // ports is checked here and then goes as it is (the receiver sees what the sender changes afterwards).\n"
	"    if (keep && ports.length !== 0 && (moving || ports.length === list.length) && !native.portsCross()) kept = true;\n"
	"    function put(x) {\n"
	"      var keys, i, n, is, name, s, v, p, info, m, tagAt, countAt;\n"
	"      if (x === undefined) { push(tape, 'u'); return; }\n"
	"      if (x === null) { push(tape, 'n'); return; }\n"
	"      switch (typeof x) {\n"
	"      case 'boolean': push(tape, x ? 't' : 'f'); return;\n"
	"      case 'number': push(tape, 'd', x); return;\n"
	"      case 'string': push(tape, 's', x); return;\n"
	"      case 'bigint':\n"
	"        s = B.bigintToString(x);\n"
	"        if (s.length > BIGINT_MAX) throw fail('A message');\n"
	"        push(tape, 'i', s); return;\n"
	"      case 'function': throw fail(B.String(x));\n"
	"      case 'symbol': throw fail('Symbol()');\n"
	"      }\n"
	"      if (native.portKind(x) !== 0) {\n"
	"        i = indexOf(ports, x);\n"
	"        if (i < 0) throw new B.DOMException(pre + 'A MessagePort could not be cloned because it was not transferred.', 'DataCloneError');\n"
	"        push(tape, 'P', i);\n"
	"        return;\n"
	"      }\n"
	"      if (B.mapHas(seen, x)) { push(tape, 'r', B.mapGet(seen, x)); return; }\n"
	"      is = brand(x);\n"
	"      if (is === ARRAY) {\n"
	"        B.mapSet(seen, x, next++);\n"
	"        // The keys are taken before any element is read, so that a getter of one adds no property to the copy.\n"
	"        keys = B.ObjectKeys(x);\n"
	"        // The indices lead the keys and the other names follow the last of them; 4294967295 is such a name.\n"
	"        for (m = keys.length; m > 0; m--) { i = index(keys[m - 1]); if (i >= 0 && i !== 4294967295) break; }\n"
	"        n = x.length; tagAt = tape.length; push(tape, 'a', n);\n"
	"        for (i = 0; i < n; i++) { if (B.hasOwn(x, i)) put(x[i]); else push(tape, 'h'); }\n"
	"        if (m === keys.length) return;\n"
	"        // An array with other properties is an 'A': the elements, the count of the names, and each name's value.\n"
	"        countAt = tape.length; push(tape, 0); n = 0;\n"
	"        for (i = m; i < keys.length; i++) { name = keys[i]; if (B.hasOwn(x, name)) { push(tape, name); put(x[name]); n++; } }\n"
	"        if (n === 0) { tape.length = countAt; return; }\n"
	"        tape[tagAt] = 'A'; tape[countAt] = n;\n"
	"        return;\n"
	"      }\n"
	"      if (is === DATE) { B.mapSet(seen, x, next++); push(tape, 'D', B.dateGetTime(x)); return; }\n"
	"      if (is === REGEXP) { B.mapSet(seen, x, next++); push(tape, 'R', B.reSource(x), B.reFlags(x)); return; }\n"
	"      if (is === BOOLEAN) { B.mapSet(seen, x, next++); push(tape, 'B', B.boolValue(x)); return; }\n"
	"      if (is === NUMBER) { B.mapSet(seen, x, next++); push(tape, 'N', B.numValue(x)); return; }\n"
	"      if (is === STRING) { B.mapSet(seen, x, next++); push(tape, 'S', B.strValue(x)); return; }\n"
	"      if (is === BIGINT) {\n"
	"        s = B.bigintToString(B.bigintValue(x));\n"
	"        if (s.length > BIGINT_MAX) throw fail('A message');\n"
	"        B.mapSet(seen, x, next++); push(tape, 'J', s); return;\n"
	"      }\n"
	"      if (is === BUFFER) {\n"
	"        if (native.detached(x)) throw new B.DOMException(pre + 'An ArrayBuffer is detached and could not be cloned.', 'DataCloneError');\n"
	"        B.mapSet(seen, x, next++);\n"
	"        if (B.abResizable(x)) push(tape, 'Z', B.abMaxByteLength(x), bytes(x));\n"
	"        else push(tape, 'X', bytes(x));\n"
	"        return;\n"
	"      }\n"
	"      if (is === DATA_VIEW) {\n"
	"        B.mapSet(seen, x, next++); push(tape, 'W'); put(B.dvBuffer(x)); push(tape, B.dvByteOffset(x), B.dvByteLength(x)); return;\n"
	"      }\n"
	"      if (is === TYPED) {\n"
	"        name = B.taTag(x);\n"
	"        if (!B.VIEWS[name] || (native.detached(x) && !native.detached(B.taBuffer(x)))) throw fail('#<' + name + '>');\n"
	"        B.mapSet(seen, x, next++); push(tape, 'V', name); put(B.taBuffer(x)); push(tape, B.taByteOffset(x), B.taLength(x)); return;\n"
	"      }\n"
	"      if (is === MAP) {\n"
	"        B.mapSet(seen, x, next++);\n"
	"        keys = []; B.mapForEach(x, function (val, key) { push(keys, key, val); });\n"
	"        push(tape, 'M', keys.length / 2);\n"
	"        for (i = 0; i < keys.length; i++) put(keys[i]);\n"
	"        return;\n"
	"      }\n"
	"      if (is === SET) {\n"
	"        B.mapSet(seen, x, next++);\n"
	"        keys = []; B.setForEach(x, function (val) { push(keys, val); });\n"
	"        push(tape, 'T', keys.length);\n"
	"        for (i = 0; i < keys.length; i++) put(keys[i]);\n"
	"        return;\n"
	"      }\n"
	"      if (is === ERROR) {\n"
	"        B.mapSet(seen, x, next++); is = B.hasOwn(x, 'cause'); name = B.String(x.name);\n"
	"        // A name the reader makes no constructor for is stored as Error.\n"
	"        push(tape, is ? 'C' : 'E', B.hasOwn(B.ERRORS, name) ? name : 'Error', B.String(x.message));\n"
	"        if (is) put(x.cause);\n"
	"        return;\n"
	"      }\n"
	"      if (is === PLATFORM) {\n"
	"        name = native.platform(x);\n"
	"        if (keep && KEPT[name] && !(moving && name === 'ImageBitmap') && indexOf(placed, x) < 0) { kept = true; return; }\n"
	"        // A picture is copied into the message now, so that a transfer that empties it afterwards takes nothing from the copy.\n"
	"        if (name === 'ImageBitmap' || name === 'OffscreenCanvas') {\n"
	"          kind = native.transferKind(x);\n"
	"          if (kind === 3) throw new B.DOMException(pre + 'The object has been detached and could not be cloned.', 'DataCloneError');\n"
	"          if (kind === 5) throw new B.DOMException(pre + 'The ImageBitmap is not origin-clean and could not be cloned.', 'DataCloneError');\n"
	"          if (name === 'OffscreenCanvas') {\n"
	"            if (indexOf(list, x) < 0) throw fail('#<OffscreenCanvas>');\n"
	"            refuseTransfer(kind, indexOf(list, x), pre);\n"
	"          }\n"
	"          v = native.transferCopy(x);\n"
	"          B.mapSet(seen, x, next++);\n"
	"          if (name === 'ImageBitmap') { push(tape, 'K', v); return; }\n"
	"          // The port the placeholder's picture comes back over goes with the message, but not to the page.\n"
	"          p = native.portsCross() ? native.canvasCarry(x) : null;\n"
	"          i = -1;\n"
	"          if (p !== null && p !== undefined) { i = ports.length; push(ports, p); }\n"
	"          else if (keep && indexOf(placed, x) >= 0) { i = -2; push(held, v); }\n"
	"          push(tape, 'O', v, i); return;\n"
	"        }\n"
	"        if (name === 'DOMException') {\n"
	"          v = native.readException(x);\n"
	"          if (v === null) throw fail('#<DOMException>');\n"
	"          B.mapSet(seen, x, next++); push(tape, 'Q', v[0], v[1]); return;\n"
	"        }\n"
	"        if (name === 'Blob' || name === 'File') {\n"
	"          p = native.clonePrelude(); info = p && p.readBlob ? p.readBlob(x) : null;\n"
	"          if (!info || brand(info.bytes) !== TYPED || B.taTag(info.bytes) !== 'Uint8Array') throw fail('#<' + name + '>');\n"
	"          B.mapSet(seen, x, next++);\n"
	"          if (name === 'File') { i = B.mathTrunc(info.modified); push(tape, 'F', B.String(info.name), B.isFinite(i) ? i + 0 : 0); }\n"
	"          else push(tape, 'L');\n"
	"          push(tape, B.String(info.type), bytes(info.bytes)); return;\n"
	"        }\n"
	"        if (name === 'FileList') {\n"
	"          p = native.clonePrelude(); v = p && p.readFileList ? p.readFileList(x) : null;\n"
	"          if (!v) throw fail('#<FileList>');\n"
	"          B.mapSet(seen, x, next++); push(tape, 'Y', v.length);\n"
	"          for (i = 0; i < v.length; i++) put(v[i]);\n"
	"          return;\n"
	"        }\n"
	"        if (name === 'ImageData') {\n"
	"          p = native.clonePrelude(); info = p && p.readImageData ? p.readImageData(x) : null;\n"
	"          if (!info || native.detached(B.taBuffer(info.data)) || B.taLength(info.data) !== info.width * info.height * 4) throw fail('#<ImageData>');\n"
	"          B.mapSet(seen, x, next++); push(tape, 'I', info.width, info.height, B.String(info.space), bytes(info.data)); return;\n"
	"        }\n"
	"        if (name === 'DOMRect' || name === 'DOMRectReadOnly') {\n"
	"          v = native.readRect(x);\n"
	"          if (v === null) throw fail('#<' + name + '>');\n"
	"          B.mapSet(seen, x, next++); push(tape, 'G', name, 4, v[0], v[1], v[2], v[3]); return;\n"
	"        }\n"
	"        if (name === 'DOMPoint' || name === 'DOMPointReadOnly' || name === 'DOMQuad' || name === 'DOMMatrix' || name === 'DOMMatrixReadOnly') {\n"
	"          v = native.readGeometry(x);\n"
	"          if (v === null) throw fail('#<' + name + '>');\n"
	"          B.mapSet(seen, x, next++); push(tape, 'G', name, v.length);\n"
	"          for (i = 0; i < v.length; i++) push(tape, v[i]);\n"
	"          return;\n"
	"        }\n"
	"        throw fail(name ? name + ' object' : '#<Object>');\n"
	"      }\n"
	"      // A WebAssembly.Module goes as it is, and its module is shared; any other object of WebAssembly's holds what a\n"
	"      // copy cannot carry, and is refused rather than copied empty.\n"
	"      if (is === WEBASSEMBLY) {\n"
	"        name = native.platform(x);\n"
	"        if (name !== 'Module') throw fail('#<' + name + '>');\n"
	"        B.mapSet(seen, x, next++); push(tape, 'K', x); return;\n"
	"      }\n"
	"      if (is !== NONE) throw fail('#<Object>');\n"
	"      B.mapSet(seen, x, next++);\n"
	"      keys = B.ObjectKeys(x);\n"
	"      push(tape, 'o'); countAt = tape.length; push(tape, 0);\n"
	"      n = 0;\n"
	"      for (i = 0; i < keys.length; i++) {\n"
	"        // A getter read before may have deleted the property.\n"
	"        name = keys[i];\n"
	"        if (B.hasOwn(x, name)) { push(tape, name); put(x[name]); n++; }\n"
	"      }\n"
	"      tape[countAt] = n;\n"
	"    }\n"
	"    put(value);\n"
	"    for (i = 0; i < ports.length; i++)\n"
	"      if (native.portKind(ports[i]) === 2) throw new B.DOMException(pre + 'Port at index ' + i + ' is already neutered.', 'DataCloneError');\n"
	"    // Nothing has left the sender up to here.\n"
	"    if (kept) return null;\n"
	"    // A getter the writing ran may have closed, transferred or given a context to a listed picture.\n"
	"    for (i = 0; i < list.length; i++) refuseTransfer(native.transferKind(list[i]), i, pre);\n"
	"    for (i = 0; i < ports.length; i++) native.portExport(ports[i]);\n"
	"    for (i = 0; i < list.length; i++) {\n"
	"      if (brand(list[i]) === BUFFER) native.detach(list[i]);\n"
	"      else if (native.transferKind(list[i]) !== 0) native.transferDetach(list[i]);\n"
	"    }\n"
	"    return tape;\n"
	"  }\n";

static const char remote_source_tail[] =
	"  var HOLE = {};\n"
	"  function read(tape) {\n"
	"    var at = 0, refs = [], ports = [], hidden = {__proto__: null}, shown = [], nth = 0, count, j, r;\n"
	"    function upTo(limit) {\n"
	"      var n = tape[at++];\n"
	"      if (typeof n !== 'number' || n !== B.mathFloor(n) || n < 0 || n > limit) throw fail('A message');\n"
	"      return n;\n"
	"    }\n"
	"    function text() { var s = tape[at++]; if (typeof s !== 'string') throw fail('A message'); return s; }\n"
	"    function readBigInt() {\n"
	"      var s = text();\n"
	"      if (s.length === 0 || s.length > BIGINT_MAX || B.reExec(BIGINT_RE, s) === null) throw fail('A message');\n"
	"      return B.BigInt(s);\n"
	"    }\n"
	"    // The bytes of an ArrayBuffer, a Blob, a File or an ImageData: the buffer C made of a block.\n"
	"    function data() {\n"
	"      var s = tape[at++];\n"
	"      if (brand(s) !== BUFFER) throw fail('A message');\n"
	"      return new B.Uint8Array(s);\n"
	"    }\n"
	"    count = upTo(tape.length - 1);\n"
	"    for (j = 0; j < count; j++) push(ports, native.portAdopt(tape[at++]));\n"
	"    // Own elements, so that a setter a page put on Array.prototype takes none of them.\n"
	"    function own(o, k, v) { B.ObjectDefineProperty(o, k, { __proto__: null, value: v, writable: true, enumerable: true, configurable: true }); }\n"
	"    function get() {\n"
	"      var tag = tape[at++], r, n, i, id, k, v, s, b, u, name, off, p;\n"
	"      switch (tag) {\n"
	"      case 'u': return undefined;\n"
	"      case 'n': return null;\n"
	"      case 't': return true;\n"
	"      case 'f': return false;\n"
	"      case 'd': n = tape[at++]; if (typeof n !== 'number') throw fail('A message'); return n;\n"
	"      case 's': return text();\n"
	"      case 'i': return readBigInt();\n"
	"      case 'r': return refs[upTo(refs.length - 1)];\n"
	"      case 'h': return HOLE;\n"
	"      case 'P': return ports[upTo(ports.length - 1)];\n"
	"      case 'a':\n"
	"      case 'A':\n"
	"        n = upTo(tape.length - at); r = new B.Array(n); push(refs, r);\n"
	"        for (i = 0; i < n; i++) { v = get(); if (v !== HOLE) own(r, i, v); }\n"
	"        // The properties of an 'A' that are no elements become the array's own, past any setter.\n"
	"        if (tag === 'A') { n = upTo(tape.length - at); for (i = 0; i < n; i++) { k = text(); own(r, k, get()); } }\n"
	"        return r;\n"
	"      case 'D': n = tape[at++]; if (typeof n !== 'number') throw fail('A message'); r = new B.Date(n); push(refs, r); return r;\n"
	"      case 'R': name = text(); s = text(); r = new B.RegExp(name, s); push(refs, r); return r;\n"
	"      case 'B': v = tape[at++]; if (typeof v !== 'boolean') throw fail('A message'); r = new B.Boolean(v); push(refs, r); return r;\n"
	"      case 'N': n = tape[at++]; if (typeof n !== 'number') throw fail('A message'); r = new B.Number(n); push(refs, r); return r;\n"
	"      case 'S': s = text(); r = new B.String(s); push(refs, r); return r;\n"
	"      case 'J': r = B.Object(readBigInt()); push(refs, r); return r;\n"
	"      case 'Q': s = text(); name = text(); r = new B.DOMException(s, name); push(refs, r); return r;\n"
	"      case 'X': b = B.taBuffer(data()); push(refs, b); return b;\n"
	"      // A resizable buffer; n: the most it may grow to.\n"
	"      case 'Z':\n"
	"        n = upTo(9007199254740991); u = data();\n"
	"        if (n < B.taLength(u)) throw fail('A message');\n"
	"        b = new B.ArrayBuffer(B.taLength(u), { __proto__: null, maxByteLength: n }); B.taSet(new B.Uint8Array(b), u);\n"
	"        push(refs, b); return b;\n"
	"      // A picture or a module the tape's array already holds as this heap's object.\n"
	"      case 'K':\n"
	"        r = tape[at++]; if (typeof r !== 'object' || r === null) throw fail('A message');\n"
	"        push(refs, r); return r;\n"
	"      case 'O':\n"
	"        r = tape[at++]; if (typeof r !== 'object' || r === null) throw fail('A message');\n"
	"        push(refs, r);\n"
	"        n = tape[at++]; if (typeof n !== 'number' || n !== B.mathFloor(n) || n >= ports.length) throw fail('A message');\n"
	"        if (n >= 0) { native.canvasAdopt(r, ports[n]); hidden[n] = true; }\n"
	"        else if (n === -2 && nth < held.length) { native.canvasTake(r, held[nth]); held[nth++] = null; }\n"
	"        return r;\n"
	"      case 'V': case 'W':\n"
	"        name = tag === 'W' ? 'DataView' : text();\n"
	"        if (name !== 'DataView' && !B.VIEWS[name]) throw fail(name);\n"
	"        id = refs.length; push(refs, null);\n"
	"        b = get(); off = upTo(9007199254740991); n = upTo(9007199254740991);\n"
	"        if (brand(b) !== BUFFER) throw fail('A message');\n"
	"        r = name === 'DataView' ? new B.DataView(b, off, n) : new B.VIEWS[name](b, off, n); refs[id] = r;\n"
	"        return r;\n"
	"      case 'M':\n"
	"        n = upTo(tape.length - at); r = new B.Map(); push(refs, r);\n"
	"        for (i = 0; i < n; i++) { k = get(); v = get(); B.mapSet(r, k, v); }\n"
	"        return r;\n"
	"      case 'T':\n"
	"        n = upTo(tape.length - at); r = new B.Set(); push(refs, r);\n"
	"        for (i = 0; i < n; i++) B.setAdd(r, get());\n"
	"        return r;\n"
	"      // An Error, with a cause that follows it for 'C'.\n"
	"      case 'E': case 'C':\n"
	"        name = text(); s = text();\n"
	"        r = new (B.hasOwn(B.ERRORS, name) ? B.ERRORS[name] : B.Error)(s); push(refs, r);\n"
	"        if (tag === 'C') B.ObjectDefineProperty(r, 'cause', { __proto__: null, value: get(), writable: true, enumerable: false, configurable: true });\n"
	"        return r;\n"
	"      case 'G':\n"
	"        name = text(); n = upTo(tape.length - at); v = [];\n"
	"        for (i = 0; i < n; i++) { k = tape[at++]; if (typeof k !== 'number') throw fail('A message'); push(v, k); }\n"
	"        if ((name === 'DOMRect' || name === 'DOMRectReadOnly') && n === 4)\n"
	"          r = native.makeRect(name === 'DOMRect', v[0], v[1], v[2], v[3]);\n"
	"        else if (((name === 'DOMPoint' || name === 'DOMPointReadOnly') && n === 4) || (name === 'DOMQuad' && n === 16) ||\n"
	"            ((name === 'DOMMatrix' || name === 'DOMMatrixReadOnly') && (n === 6 || n === 16)))\n"
	"          r = native.makeGeometry(name, v);\n"
	"        else throw fail('A message');\n"
	"        if (r === null) throw fail('A message');\n"
	"        push(refs, r);\n"
	"        return r;\n"
	"      case 'L':\n"
	"        s = text(); u = data(); p = native.clonePrelude();\n"
	"        r = p && p.makeBlob ? p.makeBlob(u, s) : new g.Blob([u], { __proto__: null, type: s });\n"
	"        push(refs, r); return r;\n"
	"      case 'F':\n"
	"        name = text(); n = tape[at++]; s = text();\n"
	"        if (typeof n !== 'number' || !B.isFinite(n)) throw fail('A message');\n"
	"        u = data(); p = native.clonePrelude();\n"
	"        r = p && p.makeFile ? p.makeFile(u, name, s, n) : new g.File([u], name, { __proto__: null, type: s, lastModified: n });\n"
	"        push(refs, r); return r;\n"
	"      case 'Y':\n"
	"        n = upTo(tape.length - at); id = refs.length; push(refs, null); v = [];\n"
	"        for (i = 0; i < n; i++) push(v, get());\n"
	"        p = native.clonePrelude(); r = p && p.makeFileList ? p.makeFileList(v) : null;\n"
	"        if (r === null) throw fail('A message');\n"
	"        refs[id] = r; return r;\n"
	"      case 'I':\n"
	"        n = upTo(9007199254740991); i = upTo(9007199254740991); s = text(); u = data();\n"
	"        if (n === 0 || i === 0 || n * i * 4 !== B.taLength(u)) throw fail('A message');\n"
	"        p = native.clonePrelude();\n"
	"        r = p && p.makeImageData ? p.makeImageData(u, n, i, s) : new g.ImageData(new B.Uint8ClampedArray(B.taBuffer(u)), n, i, { __proto__: null, colorSpace: s });\n"
	"        push(refs, r); return r;\n"
	"      case 'o':\n"
	"        n = upTo(tape.length - at); r = {}; push(refs, r);\n"
	"        for (i = 0; i < n; i++) { k = text(); own(r, k, get()); }\n"
	"        return r;\n"
	"      }\n"
	"      throw fail('A message');\n"
	"    }\n"
	"    r = get();\n"
	"    // A tape is read to its end and no further.\n"
	"    if (at !== tape.length) throw fail('A message');\n"
	"    // A port that carries a canvas's picture is not the page's.\n"
	"    for (j = 0; j < ports.length; j++) if (!hidden[j]) push(shown, ports[j]);\n"
	"    return [r, B.ObjectFreeze(shown)];\n"
	"  }\n"
	"  var REFUSALS = [null,\n"
	"    \"The frame attempting navigation of the top-level window is sandboxed, but the flag of 'allow-top-navigation' or 'allow-top-navigation-by-user-activation' is not set.\",\n"
	"    \"The frame attempting navigation of the top-level window is sandboxed with the 'allow-top-navigation-by-user-activation' flag, but has no user activation (aka gesture).\",\n"
	"    'The frame attempting navigation is sandboxed, and is therefore disallowed from navigating its ancestors.',\n"
	"    null, null];\n"
	"  function index(k) { var n; if (typeof k !== 'string') return -1; n = +k >>> 0; return '' + n === k ? n : -1; }\n"
	"  // The proxy of the window of another agent a number names: made once, from the proxy its relation goes through.\n"
	"  function windowOf(n, from) { var p = known[n]; if (p === undefined) { p = make(WINDOW, n, from); known[n] = p; } return p; }\n"
	"  function lookup(n, via) {\n"
	"    var p;\n"
	"    if (via === OPENER) {\n"
	"      p = openers[n];\n"
	"      if (p === undefined) { p = make(OPENER, n, null); openers[n] = p; }\n"
	"      return p;\n"
	"    }\n"
	"    return windowOf(n, via === TOP ? g.top : native.parent());\n"
	"  }\n"
	"  function make(kind, frame, owner) {\n"
	"    var proxy, location, post, replace, noop;\n"
	"    function closed() {\n"
	"      if (kind === OPENER) return native.opener(0, frame);\n"
	"      return native.info(kind, frame, 0) !== 0;\n"
	"    }\n"
	"    function nth(i) {\n"
	"      var r;\n"
	"      if (kind !== PARENT && kind !== TOP) return undefined;\n"
	"      if (i >= native.info(kind, frame, 1)) return undefined;\n"
	"      r = native.frameAt(kind, frame, i);\n"
	"      if (typeof r !== 'number') return r;\n"
	"      if (r === native.self(1)) return native.parent();\n"
	"      return windowOf(r, proxy);\n"
	"    }\n"
	"    function go(url, replacing, what) {\n"
	"      if (kind === WINDOW) throw blocked();\n"
	"      // The window of another view: the registry judges who may move it.\n"
	"      if (kind === OPENER) {\n"
	"        var there = B.String(url);\n"
	"        if (native.navigate(kind, frame, there, replacing) === false)\n"
	"          throw new B.DOMException(what + \": The current window does not have permission to navigate the target frame to '\" + there + \"'.\", 'SecurityError');\n"
	"        return;\n"
	"      }\n"
	"      // One string, read once: the refusal judges the place the navigation goes to.\n"
	"      var place = B.String(url), refusal = native.navigationRefusal(kind, place);\n"
	"      if (refusal) {\n"
	"        if (REFUSALS[refusal] !== null)\n"
	"          console.error(\"Unsafe attempt to initiate navigation for a frame of another origin from a sandboxed frame. \" + REFUSALS[refusal]);\n"
	"        throw new B.DOMException(what + \": The current window does not have permission to navigate the target frame to '\" + place + \"'.\", 'SecurityError');\n"
	"      }\n"
	"      native.navigate(kind, frame, place, replacing);\n"
	"    }\n"
	"    function relative(k) {\n"
	"      if (kind === OPENER) return proxy;\n"
	"      if (kind === CHILD) return k === 'top' ? owner.top : owner;\n"
	"      if (kind === WINDOW) return k === 'top' ? g.top : owner;\n"
	"      return g.top;\n"
	"    }\n"
	"    post = { postMessage(message, options, transfer) {\n"
	"      var target = '/', list;\n"
	"      if (arguments.length === 0) throw new B.TypeError(\"Failed to execute 'postMessage' on 'Window': 1 argument required, but only 0 present.\");\n"
	"      if (options !== null && typeof options === 'object' && arguments.length < 3) {\n"
	"        if (options.targetOrigin !== undefined) target = B.String(options.targetOrigin);\n"
	"        list = options.transfer;\n"
	"      } else {\n"
	"        if (options !== undefined) target = B.String(options);\n"
	"        list = transfer;\n"
	"      }\n"
	"      if (target !== '*') target = native.targetOrigin(target);\n"
	"      native.post(kind, frame, message, list, target);\n"
	"    } }.postMessage;\n"
	"    replace = native.navigationEntry(function (url) { go(url, true, \"Failed to execute 'replace' on 'Location'\"); });\n"
	"    B.ObjectDefineProperty(replace, 'name', { __proto__: null, value: 'replace', configurable: true });\n"
	"    noop = { focus() {} }.focus;\n"
	"    // The other names of the location of a window of another view, made the first time one is read.\n"
	"    var members, close;\n"
	"    if (kind === OPENER) close = { close() { native.opener(4, frame); } }.close;\n"
	"    function placeOf(k) {\n"
	"      var assign, reload;\n"
	"      if (typeof k !== 'string') throw blocked();\n"
	"      if (B.hasOwn(PLACES, k)) return native.opener(5, frame, PLACES[k]);\n"
	"      if (k !== 'toString' && k !== 'valueOf' && k !== 'assign' && k !== 'reload') throw blocked();\n"
	"      // A window of another origin is told nothing here either.\n"
	"      native.opener(5, frame, 0);\n"
	"      if (members === undefined) {\n"
	"        assign = native.navigationEntry(function (url) { go(url, false, \"Failed to execute 'assign' on 'Location'\"); });\n"
	"        reload = native.navigationEntry(function () { go(native.opener(5, frame, 0), 2, \"Failed to execute 'reload' on 'Location'\"); });\n"
	"        B.ObjectDefineProperty(assign, 'name', { __proto__: null, value: 'assign', configurable: true });\n"
	"        B.ObjectDefineProperty(reload, 'name', { __proto__: null, value: 'reload', configurable: true });\n"
	"        members = { __proto__: null,\n"
	"          toString: { toString() { return native.opener(5, frame, 0); } }.toString,\n"
	"          valueOf: { valueOf() { return location; } }.valueOf, assign: assign, reload: reload };\n"
	"      }\n"
	"      return members[k];\n"
	"    }\n"
	"    location = new B.Proxy(B.ObjectCreate(null), {\n"
	"      get: function (t, k) {\n"
	"        if (k === 'replace') return replace;\n"
	"        if (k === 'then' || k === B.symbolToPrimitive) return undefined;\n"
	"        if (k === B.symbolToStringTag) return 'Location';\n"
	"        if (kind === OPENER) return placeOf(k);\n"
	"        throw blocked();\n"
	"      },\n"
	"      set: native.navigationEntry(function (t, k, v) { if (k === 'href') { go(v, false, \"Failed to set the 'href' property on 'Location'\"); return true; } throw blocked(); }),\n"
	"      has: function () { throw blocked(); },\n"
	"      ownKeys: function () { return []; },\n"
	"      getOwnPropertyDescriptor: function () { throw blocked(); },\n"
	"      defineProperty: function () { throw blocked(); },\n"
	"      deleteProperty: function () { throw blocked(); },\n"
	"      getPrototypeOf: function () { return null; },\n"
	"      setPrototypeOf: function () { return false; },\n"
	"      preventExtensions: function () { return false; },\n"
	"      isExtensible: function () { return true; }\n"
	"    });\n"
	"    proxy = new B.Proxy(B.ObjectCreate(null), {\n"
	"      get: function (t, k) {\n"
	"        var i, r;\n"
	"        if (k === 'window' || k === 'self' || k === 'frames') return proxy;\n"
	"        if (k === 'postMessage') return post;\n"
	"        if (k === 'closed') return closed();\n"
	"        if (k === 'length') return kind === OPENER ? 0 : native.info(kind, frame, 1);\n"
	"        if (k === 'location') return location;\n"
	"        if (k === 'parent' || k === 'top') return relative(k);\n"
	"        if (k === 'opener') return kind === OPENER && native.opener(1, frame) ? g.top : null;\n"
	"        if (k === 'close' && kind === OPENER) return close;\n"
	"        if (k === 'focus' || k === 'blur' || k === 'close') return noop;\n"
	"        if (k === 'then' || k === B.symbolToPrimitive) return undefined;\n"
	"        if (k === B.symbolToStringTag) return 'Window';\n"
	"        i = index(k);\n"
	"        if (i >= 0) { r = nth(i); if (r !== undefined) return r; }\n"
	"        throw blocked();\n"
	"      },\n"
	"      set: native.navigationEntry(function (t, k, v) {\n"
	"        if (k === 'location') { go(v, false, \"Failed to set the 'location' property on 'Window'\"); return true; }\n"
	"        if (kind === OPENER && k === 'opener' && v === null) { native.opener(3, frame); return true; }\n"
	"        throw blocked();\n"
	"      }),\n"
	"      has: function (t, k) { return k === 'postMessage' || k === 'closed' || k === 'length' || k === 'location' || k === 'window' ||\n"
	"        k === 'self' || k === 'frames' || k === 'parent' || k === 'top' || k === 'opener' || k === 'focus' || k === 'blur' || k === 'close' ||\n"
	"        (index(k) >= 0 && (kind === PARENT || kind === TOP) && index(k) < native.info(kind, frame, 1)); },\n"
	"      ownKeys: function () { return []; },\n"
	"      getOwnPropertyDescriptor: function () { throw blocked(); },\n"
	"      defineProperty: function () { throw blocked(); },\n"
	"      deleteProperty: function () { throw blocked(); },\n"
	"      getPrototypeOf: function () { return null; },\n"
	"      setPrototypeOf: function () { return false; },\n"
	"      preventExtensions: function () { return false; },\n"
	"      isExtensible: function () { return true; }\n"
	"    });\n"
	"    return proxy;\n"
	"  }\n"
	"  native.setRemote(make, write, read, lookup);\n"
	"})";

/* Starts an empty tape. */
void
bind_tape_init(
	struct bind_tape *tape)
{
	/* No items. */
	wb_vector_init(&tape->items, sizeof(struct bind_tape_item));
}

/* Lets go of a tape's items and their strings, pictures, modules and bytes. */
void
bind_tape_release(
	struct bind_tape *tape)
{
	struct bind_tape_item *item;
	size_t index;

	/* Each string, block, picture and module, then the list. */
	for (index = 0; index < tape->items.count; index++) {
		item = wb_vector_at(&tape->items, index);
		free(item->bytes);
		remote_item_release(item);
	}
	wb_vector_release(&tape->items);
}

/* Tells whether a tape may be stored: 0 for one that holds a WebAssembly.Module. */
int
bind_tape_stored(
	const struct bind_tape *tape)
{
	const struct bind_tape_item *item;
	size_t index;

	/* A module's item anywhere keeps the tape out of storage. */
	for (index = 0; index < tape->items.count; index++) {
		item = wb_vector_at(&tape->items, index);
		if (item->type == BIND_TAPE_MODULE)
			return 0;
	}

	/* Succeeded: it holds only what storage may. */
	return 1;
}

/* Lists the ids of the message ports a tape's head carries (up to max); reports how many it counts. */
size_t
bind_tape_ports(
	const struct bind_tape *tape,
	uint64_t *ids,
	size_t max)
{
	const struct bind_tape_item *item;
	size_t count;
	size_t index;

	/* The head's count, a number first; a tape without a head carries none. */
	if (tape->items.count == 0)
		return 0;
	item = wb_vector_at(&tape->items, 0);
	if (item->type != BIND_TAPE_NUMBER || item->number < 1.0 || item->number > (double)REMOTE_PORTS_MAX)
		return 0;
	count = (size_t)item->number;
	if (count + 1U > tape->items.count)
		return 0;

	/* The ids follow it. */
	for (index = 0; index < count && index < max; index++) {
		item = wb_vector_at(&tape->items, index + 1U);
		ids[index] = item->type == BIND_TAPE_NUMBER ? (uint64_t)item->number : 0;
	}
	return count;
}

/* Makes a tape a note (bind.h): its one item is the note's negative number. */
int
bind_tape_note(
	struct bind_tape *tape,
	int what)
{
	struct bind_tape_item item;
	struct bind_tape_item *made;
	int error;

	/* A tape that is a note already takes the new one, with nothing to allocate. */
	if (tape->items.count == 1U) {
		made = wb_vector_at(&tape->items, 0);
		made->number = -(double)what;
		return 0;
	}

	/* The one item. */
	memset(&item, 0, sizeof(item));
	item.type = BIND_TAPE_NUMBER;
	item.number = -(double)what;
	error = wb_vector_push(&tape->items, &item);
	if (error != 0)
		return error;

	/* Succeeded: the tape says what. */
	return 0;
}

/* Which note a tape is, or 0 when it is not one. */
int
bind_tape_note_of(
	const struct bind_tape *tape)
{
	const struct bind_tape_item *item;

	/* A note is one item; a message has at least its head and its value. */
	if (tape->items.count != 1U)
		return 0;
	item = wb_vector_at(&tape->items, 0);
	if (item->type != BIND_TAPE_NUMBER || item->number >= 0.0)
		return 0;

	/* Succeeded: which note. */
	if (item->number <= -(double)BIND_NOTE_FAILED)
		return BIND_NOTE_FAILED;
	return BIND_NOTE_ENDED;
}

/*
 * Makes a window reach windows of other agents through the embedder's
 * calls; framed says it is the top-level window of a frame of another agent
 * (its parent and its top are of other agents; parent_is_top says they are
 * the same window).
 */
void
bind_window_set_remote(
	struct bind_window *window,
	const struct bind_remote_calls *calls,
	void *context,
	int framed,
	int parent_is_top)
{
	/* The calls, and what the window's parent and top are. */
	window->host.remote = calls;
	window->host.remote_context = context;
	window->remote_framed = framed;
	window->remote_parent_is_top = parent_is_top;
}

/* Keeps the origins of the documents of other agents that embed the window, nearest first, each ended by LF (the top-level window's is the last). */
int
bind_window_set_embedder_origins(
	struct bind_window *window,
	const char *origins,
	size_t length)
{
	int error;

	wb_buffer_clear(&window->embedder_origins);
	if (length == 0)
		return 0;
	error = wb_buffer_append(&window->embedder_origins, origins, length);
	if (error != 0)
		return error;
	return 0;
}

/*
 * Gives a window of a frame of another agent the list its
 * location.ancestorOrigins shows, which was made on its parent's side.  An
 * empty list (list may be NULL then) leaves it empty.  Returns 0 or ENOMEM.
 */
int
bind_window_set_ancestor_list(
	struct bind_window *window,
	const char *list,
	size_t length)
{
	int error;

	/* Starts from an empty list. */
	wb_buffer_clear(&window->ancestor_list);
	if (length == 0)
		return 0;

	/* Keeps a copy of the lines. */
	error = wb_buffer_append(&window->ancestor_list, list, length);
	if (error != 0)
		return error;

	/* Succeeded: the window shows the list. */
	return 0;
}

/* Marks what the remote prelude left in a window. */
void
bind_remote_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	/* Its functions and the proxies it made. */
	if (window->remote_maker != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->remote_maker);
	if (window->remote_write != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->remote_write);
	if (window->remote_read != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->remote_read);
	if (window->remote_lookup != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->remote_lookup);
	if (window->port_hooks != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->port_hooks);
	if (window->lock_support != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->lock_support);
	if (window->lock_hook != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->lock_hook);
	if (window->stream_support != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->stream_support);
	if (window->worker_hooks != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->worker_hooks);
	if (window->remote_parent != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->remote_parent);
	if (window->remote_top != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->remote_top);
	if (window->clone_builtins != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->clone_builtins);
	if (window->clone_prelude != NULL)
		VM_HEAP_TRACE_FIELD(heap, window->clone_prelude);
}

/*
 * Gives what a viewer sees an iframe element that shows a frame of another
 * agent as: the window the element's scripts kept, when the viewer may reach
 * the element's document, else the element's proxy of that frame.  Reports 0
 * (null when the element shows no such frame), or why not.
 */
int
bind_remote_child(
	struct bind_window *viewer,
	struct dom_element *element,
	vm_value *result)
{
	struct bind_window *owner;
	int reachable;
	int status;

	/* An element that shows no frame of another agent has none. */
	*result = VM_VALUE_NULL;
	owner = remote_child_owner(element);
	if (owner == NULL)
		return 0;

	/* A window the element's scripts kept is given only to a viewer that reaches the element's document. */
	reachable = 0;
	if (element->frame_window != NULL && viewer != NULL)
		reachable = bind_window_reachable(viewer, owner);
	if (reachable) {
		*result = vm_value_cell(element->frame_window);
		return 0;
	}

	/* Everyone else gets the element's proxy of the frame. */
	status = bind_remote_child_own(element, result);
	if (status != 0)
		return status;

	/* Succeeded: the frame as the viewer sees it. */
	return 0;
}

/*
 * Gives the proxy of the frame of another agent an iframe element shows: the
 * one the element keeps, made the first time by the element's document's
 * window.  Reports 0 (null when the element shows no such frame), or why not.
 */
int
bind_remote_child_own(
	struct dom_element *element,
	vm_value *result)
{
	struct bind_window *owner;
	uint64_t frame;
	int status;

	/* The element's frame, by its number. */
	*result = VM_VALUE_NULL;
	owner = remote_child_owner(element);
	if (owner == NULL)
		return 0;
	if (element->frame_proxy != NULL) {
		*result = vm_value_cell(element->frame_proxy);
		return 0;
	}
	frame = owner->host.remote->frame(owner->host.remote_context, element);
	if (frame == 0)
		return 0;

	/* Made once, kept by the element until it leaves its document or shows another document. */
	status = remote_make(owner, BIND_REMOTE_CHILD, frame, vm_value_cell(owner->realm->global), result);
	if (status != 0)
		return status;
	if (vm_value_is_object(*result)) {
		element->frame_proxy = vm_value_as_cell(*result);
		dom_node_barrier(&element->node, element->frame_proxy);
	}

	/* Succeeded: the proxy. */
	return 0;
}

/*
 * Gives the parent's (BIND_REMOTE_PARENT) or the top's (BIND_REMOTE_TOP)
 * proxy of the top-level window of a frame of another agent, made once and
 * kept by the window (the same one when its parent is its top).
 */
int
bind_remote_relative(
	struct bind_window *window,
	int kind,
	vm_value *result)
{
	struct vm_cell **slot;
	int status;

	/* The parent's, or the top's (the parent's when they are one). */
	if (kind == BIND_REMOTE_TOP && window->remote_parent_is_top)
		kind = BIND_REMOTE_PARENT;
	slot = kind == BIND_REMOTE_PARENT ? &window->remote_parent : &window->remote_top;
	if (*slot != NULL) {
		*result = vm_value_cell(*slot);
		return 0;
	}

	/* Made once. */
	status = remote_make(window, kind, 0, VM_VALUE_UNDEFINED, result);
	if (status != 0)
		return status;
	if (vm_value_is_object(*result))
		*slot = vm_value_as_cell(*result);

	/* Succeeded: the proxy. */
	return 0;
}

/*
 * Gives the proxy of the parent of the top-level window of a frame of
 * another agent (root), as another window of its agent (asker) sees it: the
 * asker's own parent's when both are frames of one document, else the proxy
 * the number of the parent's frame names, a frame of the top.  Reports 0
 * (null when there is none), or why not.
 */
int
bind_remote_parent_of(
	struct bind_window *asker,
	struct bind_window *root,
	vm_value *result)
{
	const struct bind_remote_calls *calls;
	uint64_t parent;
	uint64_t own;
	int status;

	/* The frames the two are the children of (every window of a frame of another agent has the frame's calls). */
	parent = 0;
	own = 0;
	calls = root->host.remote;
	if (calls != NULL && calls->self != NULL)
		parent = calls->self(root->host.remote_context, BIND_REMOTE_SELF_PARENT);
	calls = asker->host.remote;
	if (calls != NULL && calls->self != NULL)
		own = calls->self(asker->host.remote_context, BIND_REMOTE_SELF_PARENT);

	/* Another document's frame: its number, seen by the asker's own frame's window. */
	if (parent != own && parent != 0) {
		status = bind_remote_lookup(asker, parent, BIND_REMOTE_TOP, result);
		return status;
	}

	/* One document's: the asker's own proxy of it. */
	return bind_remote_relative(asker, BIND_REMOTE_PARENT, result);
}

/*
 * Gives the proxy of the window of another agent a number names, as a window
 * of that agent sees it (made once, by the window's prelude): via says whose
 * frames the number is one of, its parent's (BIND_REMOTE_PARENT) or its top's.
 * Reports 0 (null for a window the prelude cannot make), or why not.
 */
int
bind_remote_lookup(
	struct bind_window *window,
	uint64_t number,
	int via,
	vm_value *result)
{
	vm_value args[2];
	int status;

	/* The prelude's lookup, run with the number. */
	*result = VM_VALUE_NULL;
	status = bind_remote_ready(window);
	if (status != 0)
		return status;
	args[0] = vm_value_number((double)number);
	args[1] = vm_value_int32(via);
	status = vm_call(window->realm, vm_value_cell(window->remote_lookup), VM_VALUE_UNDEFINED, args, 2, result);
	if (status == VM_THROWN) {
		window->realm->exception = VM_VALUE_UNDEFINED;
		*result = VM_VALUE_NULL;
		return 0;
	}
	if (status != 0)
		*result = VM_VALUE_NULL;
	return status;
}

/*
 * Gives the object by which a top-level window sees the top-level window of
 * another view a number of the registry names: the same one each time, made by
 * the window's prelude (null for the number 0).  Reports 0, or a fatal error.
 */
int
bind_opener_proxy(
	struct bind_window *window,
	uint64_t number,
	vm_value *value)
{
	int status;

	/* No window has the number 0. */
	*value = VM_VALUE_NULL;
	if (number == 0U)
		return 0;

	/* The prelude keeps the one it made of each number. */
	status = bind_remote_lookup(window, number, BIND_REMOTE_OPENER, value);
	if (status != 0)
		return status;

	/* Succeeded: the window as this one sees it. */
	return 0;
}

/*
 * Asks the registry of the views' windows, through the window's host, what op
 * (a BIND_OPENER_) says of the window a number names (0: the window itself).
 * Reports 0, ENOENT when the window reaches no registry, or what the asking
 * reports.
 */
int
bind_opener_ask(
	struct bind_window *window,
	int op,
	uint64_t number,
	struct wb_buffer *text,
	uint64_t *answer)
{
	int status;

	/* A window that reaches no other view has no such window. */
	if (window->host.remote == NULL || window->host.remote->opener == NULL || window->detached)
		return ENOENT;

	/* The embedder's answer. */
	status = window->host.remote->opener(window->host.remote_context, window, op, number, text, answer);
	if (status != 0)
		return status;

	/* Succeeded: asked. */
	return 0;
}

/*
 * Delivers a message from a window of another agent to a window (a task
 * of the window's thread): unless the window's origin is not the one the
 * message may go to, its value is read from the tape into the window's
 * heap and a trusted MessageEvent with the sender's origin, its proxy as
 * the source and the message ports it carries is dispatched at the window.  The source is the proxy of
 * the sender as the window sees it (struct bind_remote_source): its parent's
 * or its top's, the frame an iframe element of its agent shows, a window of
 * another agent its number names, a window of another view, or null.  A value that cannot be read is told as a
 * messageerror event with a null value and no port.  Reports 0 (a message that may not go there is dropped), or a
 * fatal error.
 */
int
bind_remote_deliver(
	struct bind_window *window,
	struct bind_tape *tape,
	const char *origin,
	const char *target_origin,
	const struct bind_remote_source *from)
{
	struct vm_realm *realm;
	struct bind_window *sender;
	struct bind_event *event;
	struct vm_string *type;
	struct vm_cell *roots[2];
	struct wb_buffer own;
	vm_value value;
	vm_value ports;
	vm_value event_value;
	vm_value source;
	unsigned registered;
	unsigned index;
	int canceled;
	int unreadable;
	size_t mark;
	int status;

	/* A window gone, or of another origin than the one the message may go to (the ports the message carries are closed). */
	if (window->detached) {
		bind_port_drop(window, tape);
		return 0;
	}
	realm = window->realm;
	if (strcmp(target_origin, "*") != 0) {
		/* "null" (an opaque origin, or the file profile) is never a window's of another agent. */
		wb_buffer_init(&own);
		status = remote_origin(window, &own);
		if (status != 0 || strcmp(target_origin, "null") == 0 || strcmp(wb_buffer_string(&own), target_origin) != 0) {
			wb_buffer_release(&own);
			bind_port_drop(window, tape);
			return status == ENOMEM ? ENOMEM : 0;
		}
		wb_buffer_release(&own);
	}
	status = bind_remote_ready(window);
	if (status != 0) {
		bind_port_drop(window, tape);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &event_value);
	vm_pin_local(window->realm->heap, &ports);
	vm_pin_local(window->realm->heap, &source);
	vm_pin_local(window->realm->heap, &value);

	/* The temporary roots: what the reader made of the tape (the value and the ports) and the event. */
	roots[0] = NULL;
	roots[1] = NULL;
	registered = 0;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0) {
			bind_port_drop(window, tape);
			goto done;
		}
		registered++;
	}

	/* The value and the ports, read in the window's heap (the console is told of one that cannot be). */
	status = bind_remote_read(window, tape, &roots[0], &value, &ports);
	if (status != 0)
		goto done;

	/* A window that went while the value was read hears nothing; one still here is told that it could not be read. */
	unreadable = 0;
	if (roots[0] == NULL) {
		if (window->detached)
			goto done;
		value = VM_VALUE_NULL;
		ports = VM_VALUE_NULL;
		unreadable = 1;
	}

	/* The source as the window sees it. */
	source = VM_VALUE_NULL;
	switch (from->kind) {
	case BIND_REMOTE_CHILD:
		status = bind_remote_child(window, from->element, &source);
		break;
	case BIND_REMOTE_WINDOW:
		sender = remote_local(window, from->number);
		if (sender != NULL)
			status = bind_window_view(realm, window, sender, &source);
		else
			status = bind_remote_lookup(window, from->number, from->via, &source);
		break;
	case BIND_REMOTE_NOBODY:
		status = 0;
		break;
	case BIND_REMOTE_OPENER:
		/* The sender's proxy whether or not it is still there, so that an answer sent before it closed names it. */
		status = bind_opener_proxy(window, from->number, &source);
		break;
	default:
		status = bind_remote_relative(window, from->kind, &source);
		break;
	}
	if (status != 0)
		goto done;

	/* The event: its data, its origin, its source, its ports. */
	type = vm_atom_from_ascii(realm->heap, unreadable ? "messageerror" : "message");
	if (type == NULL) {
		status = ENOMEM;
		goto done;
	}
	status = bind_event_create(window, BIND_MESSAGE_EVENT, type, &event_value, &event);
	if (status != 0)
		goto done;
	roots[1] = vm_value_as_cell(event_value);
	event->detail = value;
	event->source = source;
	event->trusted = 1;
	vm_heap_barrier_value(realm->heap, &event->cell, value);
	vm_heap_barrier_value(realm->heap, &event->cell, source);
	event->origin = vm_string_from_utf8(realm->heap, origin, strlen(origin));
	if (event->origin == NULL) {
		status = ENOMEM;
		goto done;
	}
	vm_heap_barrier(realm->heap, &event->cell, event->origin);
	event->ports = ports;
	vm_heap_barrier_value(realm->heap, &event->cell, ports);

	/* Dispatched now: this is the task. */
	status = bind_dispatch(window, vm_value_cell(realm->global), event_value, &canceled);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}

done:
	/* The roots go on either outcome. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	return status;
}

/*
 * Reads a message's tape into a window's heap with the window's reader, the
 * window's remote prelude run first if it has not: its value, and the array of
 * the ports it carries.  The array the reader gives, which holds both, goes
 * into a root slot of the caller's, so both live while the caller keeps it.
 * Whatever fails here is the receiving window's alone: the message is dropped,
 * its ports closed, the window's console told and the slot left empty.  A
 * window gone by then takes nothing.  Reports 0, or VM_TERMINATED (the ports
 * closed too).
 */
int
bind_remote_read(
	struct bind_window *window,
	struct bind_tape *tape,
	struct vm_cell **holder,
	vm_value *value,
	vm_value *ports)
{
	struct vm_realm *realm;
	vm_value array;
	vm_value read;
	size_t mark;
	int status;

	/* The window's prelude runs its own page's code, which may take the window away. */
	*value = VM_VALUE_UNDEFINED;
	*ports = VM_VALUE_UNDEFINED;
	realm = window->realm;
	status = bind_remote_ready(window);
	if (status == 0 && window->detached) {
		bind_port_drop(window, tape);
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &array);
	vm_pin_local(window->realm->heap, &read);

	/* The reader's answer: the value and the ports. */
	if (status == 0)
		status = bind_remote_tape_take(realm, tape, &array);
	if (status == 0)
		status = vm_call(realm, vm_value_cell(window->remote_read), VM_VALUE_UNDEFINED, &array, 1, &read);
	if (status == 0)
		status = vm_get(realm, read, vm_value_int32(0), value);
	if (status == 0)
		status = vm_get(realm, read, vm_value_int32(1), ports);

	/* Publishes the holder cell only after the final collection-capable vm_get completes. */
	if (status == 0) {
		*holder = vm_value_as_cell(read);
		return vm_pin_return(window->realm->heap, mark, 0);
	}

	/* A message that could not be read: nobody takes it, and a task asked to end goes on ending. */
	*holder = NULL;
	*value = VM_VALUE_UNDEFINED;
	*ports = VM_VALUE_UNDEFINED;
	bind_port_drop(window, tape);
	if (status == VM_TERMINATED)
		return vm_pin_return(window->realm->heap, mark, status);
	realm->exception = VM_VALUE_UNDEFINED;
	bind_console(window, BIND_CONSOLE_ERROR, "A message from a frame of another origin could not be read");
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Points a window at a URL for a window of another agent (its location
 * set through a proxy): a top-level window asks the program, as its own
 * script would; a frame's is loaded into its iframe at the next scan.  post
 * (copied; NULL: nothing) is what a form's submission posts there.
 */
int
bind_window_request_navigation(
	struct bind_window *window,
	const struct bind_origin *initiator,
	const char *referrer,
	int referrer_policy,
	const char *url,
	int replace,
	const char *rules,
	const struct bind_post *post)
{
	struct bind_post *posted;
	char *copy;
	char *from;
	char *carried;
	int started;
	int status;

	/* A window gone navigates nowhere. */
	if (window->detached)
		return 0;

	/* A frame's, which replaces the frame's entry when asked to. */
	if (window->frame != NULL) {
		status = bind_frame_navigate(window, initiator, referrer, referrer_policy, url, strlen(url), rules, post, &started);
		if (status == 0 && started)
			bind_session_ask(window->frame, replace);
		return status;
	}

	/* A top-level window's, which the program takes (bind_take_navigation). */
	copy = strdup(url);
	from = initiator != NULL ? strdup(referrer != NULL ? referrer : "") : NULL;
	carried = rules != NULL ? strdup(rules) : NULL;
	posted = post != NULL ? bind_post_create(post->content_type, post->body, post->length) : NULL;
	if (copy == NULL || (initiator != NULL && from == NULL) || (rules != NULL && carried == NULL) || (post != NULL && posted == NULL)) {
		free(copy);
		free(from);
		free(carried);
		free(posted);
		return ENOMEM;
	}
	window->navigation_serial++;
	window->planned_form = 0;
	free(window->top_navigation_rules);
	window->top_navigation_rules = carried;
	free(window->top_navigation);
	free(window->top_navigation_post);
	window->top_navigation_post = posted;
	free(window->top_navigation_referrer);
	window->top_navigation = copy;
	window->top_navigation_referrer = from;
	window->top_navigation_replace = replace;
	window->top_navigation_reload = 0;
	window->top_navigation_policy = 0;
	if (initiator != NULL)
		window->top_navigation_policy = referrer_policy != 0 ? referrer_policy : NET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
	window->top_navigation_foreign = initiator != NULL;

	/* Another window's script stands behind it, not a user: one that had a user's activation touched this window too, or says so after. */
	window->top_navigation_scripted = initiator != NULL;
	window->top_navigation_token = 0;
	if (initiator != NULL)
		window->top_navigation_initiator = *initiator;
	return 0;
}

/*
 * Tells whether the navigation a top-level window has not handed over yet (bind_take_navigation) was asked for by
 * another window's script, and then gives that window's origin.
 */
int
bind_navigation_initiator(
	const struct bind_window *window,
	struct bind_origin *origin)
{
	if (window == NULL || window->top_navigation == NULL || window->top_navigation_referrer == NULL)
		return 0;
	*origin = window->top_navigation_initiator;
	return 1;
}

/* Tells whether the navigation a top-level window has not handed over yet was asked for by a script without a user's activation. */
int
bind_navigation_scripted(
	const struct bind_window *window)
{
	return window != NULL && window->top_navigation != NULL && window->top_navigation_scripted;
}

/* Tells whether that navigation may use a text directive though no activation stands behind it. */
int
bind_navigation_text_token(
	const struct bind_window *window)
{
	return window != NULL && window->top_navigation != NULL && window->top_navigation_token;
}

/* Tells whether the navigation a top-level window has not handed over yet is its document's reload by a script (location.reload()). */
int
bind_navigation_reload(
	const struct bind_window *window)
{
	return window != NULL && window->top_navigation != NULL && window->top_navigation_reload;
}

/* Appends the referrer URL the window whose script asked for a pending navigation gave (1; empty: none), else 0 (the page's own is used). */
int
bind_navigation_referrer(
	const struct bind_window *window,
	struct wb_buffer *out)
{
	if (window == NULL || window->top_navigation == NULL || window->top_navigation_referrer == NULL)
		return 0;
	/* A referrer that cannot be copied leaves none, not the page's own. */
	(void)wb_buffer_append_string(out, window->top_navigation_referrer);
	return 1;
}

/* Captures the realm's built-ins for structuredClone and message serialization before page scripts run. */
int
bind_clone_builtins_install(
	struct bind_window *window)
{
	struct vm_realm *realm;
	vm_value maker;
	vm_value global;
	vm_value builtins;
	size_t mark;
	int status;

	/* Captures once per window. */
	if (window->clone_builtins != NULL)
		return 0;
	realm = window->realm;

	/* Keeps values across allocations that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &maker);
	vm_pin_local(realm->heap, &global);
	vm_pin_local(realm->heap, &builtins);

	/* Evaluates the capture closure against the window's global object. */
	global = vm_value_cell(realm->global);
	status = js_builtin_evaluate_static(realm, remote_builtins_source, remote_builtins_source, sizeof(remote_builtins_source) - 1U, 1, &maker);
	if (status == 0)
		status = vm_call(realm, maker, VM_VALUE_UNDEFINED, &global, 1U, &builtins);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(realm->heap, mark, EINVAL);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!vm_value_is_object(builtins))
		return vm_pin_return(realm->heap, mark, EINVAL);
	window->clone_builtins = vm_value_as_cell(builtins);

	/* Succeeded: the window keeps the captured built-ins. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Marks an object with VM_KIND_PLATFORM and an ASCII interface name atom without overwriting native C payloads. */
int
bind_platform_brand(
	struct vm_heap *heap,
	vm_value target,
	const char *name)
{
	struct vm_string *atom;
	struct vm_object *object;
	size_t mark;
	int is_object;
	int is_string;

	/* Ignores non-objects. */
	is_object = vm_value_is_object(target);
	if (!is_object)
		return 0;

	/* Keeps target rooted across atom interning. */
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &target);

	/* Interns the name atom before mutating the object. */
	atom = vm_atom_from_ascii(heap, name);
	if (atom == NULL)
		return vm_pin_return(heap, mark, ENOMEM);

	/* Leaves existing non-string native payloads intact. */
	object = vm_object_of(target);
	if (object->kind == VM_KIND_PLATFORM) {
		is_string = vm_value_is_string(object->internal);
		if (object->internal != VM_VALUE_EMPTY && object->internal != VM_VALUE_UNDEFINED && !is_string)
			return vm_pin_return(heap, mark, 0);
	} else if (object->kind != VM_KIND_OBJECT) {
		return vm_pin_return(heap, mark, 0);
	}
	object->kind = VM_KIND_PLATFORM;
	vm_write(heap, object, &object->internal, vm_value_cell(atom));

	/* Succeeded: the object carries its platform brand. */
	return vm_pin_return(heap, mark, 0);
}

/* Marks an object with VM_KIND_PLATFORM and a script string interface name atom without overwriting native C payloads. */
int
bind_platform_brand_value(
	struct vm_heap *heap,
	vm_value target,
	vm_value name)
{
	struct vm_string *atom;
	struct vm_object *object;
	size_t mark;
	int is_object;
	int is_string;

	/* Ignores calls without an object and a string name. */
	is_object = vm_value_is_object(target);
	is_string = vm_value_is_string(name);
	if (!is_object || !is_string)
		return 0;

	/* Keeps target and name rooted across atom interning. */
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &target);
	vm_pin_argument(heap, &name);

	/* Interns the name atom before mutating the object. */
	atom = vm_atom_from_text(heap, vm_text_of(name));
	if (atom == NULL)
		return vm_pin_return(heap, mark, ENOMEM);

	/* Leaves existing non-string native payloads intact. */
	object = vm_object_of(target);
	if (object->kind == VM_KIND_PLATFORM) {
		is_string = vm_value_is_string(object->internal);
		if (object->internal != VM_VALUE_EMPTY && object->internal != VM_VALUE_UNDEFINED && !is_string)
			return vm_pin_return(heap, mark, 0);
	} else if (object->kind != VM_KIND_OBJECT) {
		return vm_pin_return(heap, mark, 0);
	}
	object->kind = VM_KIND_PLATFORM;
	vm_write(heap, object, &object->internal, vm_value_cell(atom));

	/* Succeeded: the object carries its platform brand. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * brand(value): reports the engine's internal kind of an object regardless of
 * its realm, prototype or Symbol.toStringTag properties.
 */
int
bind_clone_brand(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_object *object;
	const char *wasm_name;
	vm_value value;
	int is_object;
	int is_global;
	int brand;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* Non-objects carry no internal object brand. */
	*result = vm_value_int32(BIND_BRAND_NONE);
	value = js_argument(args, count, 0);
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;

	/* Maps vm_object.kind directly to a BIND_BRAND_* constant. */
	object = vm_object_of(value);
	switch (object->kind) {
	case VM_KIND_OBJECT:
		is_global = bind_window_is_global(object);

		/* An object of WebAssembly's is told by the body inside, which no script can change. */
		wasm_name = NULL;
#if VM_HEAP_NEW
		wasm_name = wasm_api_kind(value);
#endif
		if (is_global)
			brand = BIND_BRAND_PLATFORM;
		else if (wasm_name != NULL)
			brand = BIND_BRAND_WEBASSEMBLY;
		else
			brand = BIND_BRAND_NONE;
		break;
	case VM_KIND_ARRAY:
		brand = BIND_BRAND_ARRAY;
		break;
	case VM_KIND_DATE:
		brand = BIND_BRAND_DATE;
		break;
	case VM_KIND_REGEXP:
		brand = BIND_BRAND_REGEXP;
		break;
	case VM_KIND_BOOLEAN:
		brand = BIND_BRAND_BOOLEAN;
		break;
	case VM_KIND_NUMBER:
		brand = BIND_BRAND_NUMBER;
		break;
	case VM_KIND_STRING:
		brand = BIND_BRAND_STRING;
		break;
	case VM_KIND_BIGINT:
		brand = BIND_BRAND_BIGINT;
		break;
	case VM_KIND_ERROR:
		brand = BIND_BRAND_ERROR;
		break;
	case VM_KIND_ARRAY_BUFFER:
		brand = BIND_BRAND_BUFFER;
		break;
	case VM_KIND_TYPED_ARRAY:
		brand = BIND_BRAND_TYPED;
		break;
	case VM_KIND_DATA_VIEW:
		brand = BIND_BRAND_DATA_VIEW;
		break;
	case VM_KIND_MAP:
		brand = BIND_BRAND_MAP;
		break;
	case VM_KIND_SET:
		brand = BIND_BRAND_SET;
		break;
	case VM_KIND_PLATFORM:
	case VM_KIND_WEAK_REF:
	case VM_KIND_FINALIZATION_REGISTRY:
		brand = BIND_BRAND_PLATFORM;
		break;
	case VM_KIND_FUNCTION:
		brand = BIND_BRAND_FUNCTION;
		break;
	case VM_KIND_PROXY:
		brand = BIND_BRAND_PROXY;
		break;
	case VM_KIND_ARGUMENTS:
		brand = BIND_BRAND_ARGUMENTS;
		break;
	case VM_KIND_PROMISE:
		brand = BIND_BRAND_PROMISE;
		break;
	case VM_KIND_WEAK_MAP:
		brand = BIND_BRAND_WEAK_MAP;
		break;
	case VM_KIND_WEAK_SET:
		brand = BIND_BRAND_WEAK_SET;
		break;
	case VM_KIND_SYMBOL:
		brand = BIND_BRAND_SYMBOL;
		break;
	case VM_KIND_GENERATOR:
	case VM_KIND_ASYNC_GENERATOR:
		brand = BIND_BRAND_GENERATOR;
		break;
	case VM_KIND_ITERATOR:
	default:
		brand = BIND_BRAND_EXOTIC;
		break;
	}

	/* Succeeded: reports the object's brand. */
	*result = vm_value_int32(brand);
	return 0;
}

/* copyModule(value): a new Module object sharing a Module's module, or null for any other value. */
int
bind_clone_module(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
#if VM_HEAP_NEW
	struct wasm_shared_module *shared;
#endif
	int status;

	UNUSED_PARAMETER(this_value);

	/* The module of the value, when it is a Module; the older heap has none. */
	*result = VM_VALUE_NULL;
	status = 0;
#if VM_HEAP_NEW
	shared = wasm_api_module_of(js_argument(args, count, 0));

	/* The copy, of this realm's class; the value holds the module meanwhile. */
	if (shared != NULL)
		status = wasm_api_module_copy(realm, shared, result);
#else
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
#endif

	/* Succeeded, or the error of the making. */
	return status;
}

/*
 * platform(value): reports the WebIDL interface name of a platform object from
 * its internal native state or brand atom without reading page-writable
 * properties, or "" for an ordinary or unnamed platform object.
 */
int
bind_clone_platform(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct vm_object *object;
	struct vm_string *atom;
	const char *name;
	const char *wasm_name;
	vm_value value;
	int is_object;
	int is_global;
	int is_mutable;
	int is_rect;
	int is_exception;
	int is_string;

	UNUSED_PARAMETER(this_value);

	/* Inspects value before any heap allocation so GC cannot move it. */
	name = "";
	value = js_argument(args, count, 0);
	is_object = vm_value_is_object(value);
	if (is_object) {
		/* Identifies Window globals and WebAssembly's objects before platform kind checks. */
		object = vm_object_of(value);
		is_global = bind_window_is_global(object);
		wasm_name = NULL;
#if VM_HEAP_NEW
		wasm_name = wasm_api_kind(value);
#endif
		if (is_global) {
			name = "Window";
		} else if (wasm_name != NULL) {
			name = wasm_name;
		} else if (object->kind == VM_KIND_WEAK_REF) {
			name = "WeakRef";
		} else if (object->kind == VM_KIND_FINALIZATION_REGISTRY) {
			name = "FinalizationRegistry";
		} else if (object->kind == VM_KIND_PLATFORM) {
			if (bind_image_bitmap_of(value) != NULL) {
				name = "ImageBitmap";
			} else if (bind_canvas_offscreen_of(value) != NULL) {
				name = "OffscreenCanvas";
			} else {
				/* Checks native DOMRect, DOMException, then script-stamped brand atoms. */
				is_mutable = 0;
				is_rect = bind_dom_rect_info(value, &is_mutable, NULL);
				if (is_rect) {
					name = is_mutable ? "DOMRect" : "DOMRectReadOnly";
				} else {
					is_exception = bind_dom_exception_info(value, NULL, NULL);
					if (is_exception) {
						name = "DOMException";
					} else {
						is_string = vm_value_is_string(object->internal);
						if (is_string) {
							*result = object->internal;
							return 0;
						}
					}
				}
			}
		}
	}

	/* Returns the interned interface name (or empty string). */
	atom = vm_atom_from_ascii(realm->heap, name);
	if (atom == NULL)
		return ENOMEM;
	*result = vm_value_cell(atom);

	/* Succeeded: reports the platform interface name. */
	return 0;
}

/* readRect(value): returns [x, y, width, height] for a DOMRect or DOMRectReadOnly, else null. */
int
bind_clone_read_rect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double coords[4];
	vm_value items[4];
	int is_rect;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Extracts the rectangle coordinates directly from the native cell. */
	*result = VM_VALUE_NULL;
	is_rect = bind_dom_rect_info(js_argument(args, count, 0), NULL, coords);
	if (!is_rect)
		return 0;
	items[0] = vm_value_number(coords[0]);
	items[1] = vm_value_number(coords[1]);
	items[2] = vm_value_number(coords[2]);
	items[3] = vm_value_number(coords[3]);
	status = js_builtin_array(realm, items, 4U, result);
	if (status != 0)
		return status;

	/* Succeeded: reports the four rectangle numbers. */
	return 0;
}

/* makeRect(mutable, x, y, width, height): builds a DOMRect or DOMRectReadOnly directly. */
int
bind_clone_make_rect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double coords[4];
	unsigned index;
	int is_mutable;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Validates the mutability flag and four coordinates. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window == NULL || count < 5U)
		return 0;
	is_mutable = args[0] == VM_VALUE_TRUE;
	for (index = 0; index < 4U; index++) {
		if (!vm_value_is_number(args[index + 1U]))
			return 0;
		coords[index] = vm_value_as_number(args[index + 1U]);
	}

	/* Constructs the requested mutable or read-only rectangle. */
	if (is_mutable)
		status = bind_rect_create(window, coords[0], coords[1], coords[2], coords[3], result);
	else
		status = bind_rect_readonly_create(window, coords[0], coords[1], coords[2], coords[3], result);
	if (status != 0)
		return status;

	/* Succeeded: the rectangle is ready. */
	return 0;
}

/* readException(value): returns [message, name] for a DOMException, else null. */
int
bind_clone_read_exception(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_string *name;
	struct vm_string *message;
	vm_value items[2];
	size_t mark;
	int is_exception;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Extracts message and name directly from the native DOMException cell. */
	*result = VM_VALUE_NULL;
	name = NULL;
	message = NULL;
	is_exception = bind_dom_exception_info(js_argument(args, count, 0), &name, &message);
	if (!is_exception)
		return 0;

	/* Keeps both strings rooted while allocating the result array. */
	mark = vm_pin_enter(realm->heap);
	items[0] = vm_value_cell(message);
	items[1] = vm_value_cell(name);
	vm_pin_local_values(realm->heap, items, 2U);
	status = js_builtin_array(realm, items, 2U, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: reports the exception's message and name. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* readGeometry(value): returns the numeric array for a DOMPoint/Quad/Matrix, else null. */
int
bind_clone_read_geometry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* Forwards to the unmodifiable geometry script group reader. */
	status = bind_surface_geometry_read(realm, js_argument(args, count, 0), result);
	if (status != 0)
		return status;

	/* Succeeded: reports the geometry numbers or null. */
	return 0;
}

/* makeGeometry(name, values): builds a DOMPoint/Quad/Matrix from its interface name and numbers. */
int
bind_clone_make_geometry(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* Forwards to the unmodifiable geometry script group maker. */
	status = bind_surface_geometry_make(realm, js_argument(args, count, 0), js_argument(args, count, 1), result);
	if (status != 0)
		return status;

	/* Succeeded: reports the constructed geometry object. */
	return 0;
}

/* clonePrelude(): returns the window's unmodifiable prelude clone helpers object, or null. */
int
bind_clone_prelude_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Returns the prelude helpers object installed when the window initialized. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window != NULL && window->clone_prelude != NULL)
		*result = vm_value_cell(window->clone_prelude);

	/* Succeeded: reports the helpers object or null. */
	return 0;
}

/* Runs the remote prelude in a window the first time it needs it (its natives are this file's). */
int
bind_remote_ready(
	struct bind_window *window)
{
	static const struct {
		const char *name;
		unsigned length;
		vm_native native;
	} natives[] = {
		{ "setRemote", 4, remote_set },
		{ "post", 5, remote_post },
		{ "targetOrigin", 1, remote_target_origin },
		{ "navigate", 4, remote_navigate },
		{ "navigationEntry", 1, bind_navigation_entry },
		{ "navigationRefusal", 2, bind_navigation_refusal },
		{ "info", 3, remote_info },
		{ "opener", 3, remote_opener },
		{ "frameAt", 3, remote_frame_at },
		{ "self", 1, remote_self },
		{ "parent", 0, remote_parent },
		{ "detach", 1, remote_detach },
		{ "detached", 1, remote_detached },
		{ "held", 1, bind_clone_buffer_held },
		{ "tapeBytes", 1, remote_tape_bytes },
		{ "blocked", 0, remote_blocked },
		{ "brand", 1, bind_clone_brand },
		{ "platform", 1, bind_clone_platform },
		{ "transferKind", 1, bind_clone_transfer_kind },
		{ "transferCopy", 1, bind_clone_transfer_copy },
		{ "transferDetach", 1, bind_clone_transfer_detach },
		{ "readRect", 1, bind_clone_read_rect },
		{ "makeRect", 5, bind_clone_make_rect },
		{ "readException", 1, bind_clone_read_exception },
		{ "readGeometry", 1, bind_clone_read_geometry },
		{ "makeGeometry", 2, bind_clone_make_geometry },
		{ "clonePrelude", 0, bind_clone_prelude_get },
		{ "portsCross", 0, remote_ports_cross },
		{ "portKind", 1, bind_port_kind },
		{ "portExport", 1, bind_port_export },
		{ "portAdopt", 1, bind_port_adopt },
		{ "canvasPlaced", 1, bind_canvas_placed },
		{ "canvasCarry", 1, bind_port_canvas_carry },
		{ "canvasAdopt", 2, bind_port_canvas_adopt },
		{ "canvasTake", 2, bind_canvas_take },
	};
	struct vm_realm *realm;
	struct vm_string *source;
	struct wb_buffer joined;
	vm_value object;
	vm_value function;
	vm_value message;
	vm_value maker;
	vm_value args[3];
	vm_value ignored;
	size_t index;
	struct vm_function *made;
	size_t mark;
	int status;

	/* Once. */
	if (window->remote_maker != NULL)
		return 0;
	status = bind_clone_builtins_install(window);
	if (status != 0)
		return status;
	realm = window->realm;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	args[0] = VM_VALUE_UNDEFINED;
	args[1] = VM_VALUE_UNDEFINED;
	args[2] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, args, 3U);
	vm_pin_local(realm->heap, &function);
	vm_pin_local(realm->heap, &ignored);
	vm_pin_local(realm->heap, &maker);
	vm_pin_local(realm->heap, &message);
	vm_pin_local(realm->heap, &object);

	/* The natives. */
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	args[0] = object;
	args[1] = vm_value_cell(realm->global);
	args[2] = vm_value_cell(window->clone_builtins);
	for (index = 0; index < sizeof(natives) / sizeof(natives[0]); index++) {
		status = js_builtin_function(realm, natives[index].name, natives[index].length, natives[index].native, NULL, &made);
		if (status == 0)
			function = vm_value_cell(made);
		if (status == 0 && natives[index].native == remote_blocked) {
			status = js_builtin_string(realm, REMOTE_BLOCKED, &message);
			if (status == 0) {
				made = vm_function_of(function);
				vm_write(realm->heap, made, &made->data, message);
			}
		}
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(object), natives[index].name, function, JS_BUILTIN_METHOD);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The source, run with them (cached across realms and heaps by remote_source_head). */
	status = js_builtin_run_kept(realm, remote_source_head, &maker);
	if (status == ENOENT) {
		wb_buffer_init(&joined);
		status = wb_buffer_append(&joined, remote_source_head, sizeof(remote_source_head) - 1U);
		if (status == 0)
			status = wb_buffer_append(&joined, remote_source_tail, sizeof(remote_source_tail) - 1U);
		source = NULL;
		if (status == 0) {
			source = vm_string_from_utf8(realm->heap, wb_buffer_string(&joined), joined.length);
			if (source == NULL)
				status = ENOMEM;
		}
		wb_buffer_release(&joined);
		if (status == 0)
			status = js_builtin_evaluate_keep(realm, remote_source_head, source, 1, &maker);
	}
	if (status == 0)
		status = vm_call(realm, maker, VM_VALUE_UNDEFINED, args, 3U, &ignored);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(realm->heap, mark, EINVAL);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (window->remote_maker == NULL)
		return vm_pin_return(realm->heap, mark, EINVAL);

	/* Succeeded: the functions are the window's. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* setRemote(maker, write, read, lookup): the remote prelude's functions. */
static int
remote_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	unsigned index;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	for (index = 0; index < 4U; index++) {
		if (!vm_value_is_callable(js_argument(args, count, index)))
			return vm_throw_type_error(realm, "setRemote: a parameter is not a function.");
	}
	window = bind_window_of(realm);
	window->remote_maker = vm_value_as_cell(args[0]);
	window->remote_write = vm_value_as_cell(args[1]);
	window->remote_read = vm_value_as_cell(args[2]);
	window->remote_lookup = vm_value_as_cell(args[3]);
	return 0;
}

/*
 * post(kind, frame, message, transfer, targetOrigin): a message given to the embedder.  The sender is the window whose
 * script posts (HTML's incumbent), which may be another window than the proxy's of the same agent: the message is
 * written by its prelude, in its realm, and its origin is the message's.  A message to the window of another view
 * carries no port, and one the embedder has no room for (ENOBUFS) is dropped with a line in the sender's console.
 */
static int
remote_post(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *sender;
	struct bind_tape tape;
	vm_value pass[6];
	unsigned passed;
	unsigned slot;
	struct wb_buffer target;
	struct wb_buffer origin;
	double kind;
	double frame;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	sender = bind_window_incumbent(realm);
	if (sender->detached || sender->document == NULL)
		sender = window;
	status = vm_to_number(realm, js_argument(args, count, 0), &kind);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 1), &frame);
	if (status == 0)
		status = bind_remote_ready(sender);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	for (slot = 0; slot < 6U; slot++)
		pass[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, pass, 6U);

	/* The message and its transfer list written by the sender's prelude (its transfer list let go even when nothing is sent). */
	pass[0] = js_argument(args, count, 2);
	pass[1] = js_argument(args, count, 3);
	passed = 2;

	/* For the window of another view the writer is told to carry no port (its sixth argument). */
	if ((int)kind == BIND_REMOTE_OPENER) {
		pass[5] = VM_VALUE_TRUE;
		passed = 6;
	}

	bind_tape_init(&tape);
	status = bind_remote_write(realm, sender, pass, passed, &tape);
	if (status != 0)
		return status;
	if (window->host.remote == NULL || window->detached) {
		bind_port_drop(sender, &tape);
		bind_tape_release(&tape);
		return 0;
	}

	/* The origin it may go to and the sender's. */
	wb_buffer_init(&target);
	wb_buffer_init(&origin);
	status = remote_utf8(realm, js_argument(args, count, 4), &target);
	if (status == 0)
		status = remote_origin(sender, &origin);
	if (status == 0)
		status = window->host.remote->post(window->host.remote_context, sender, (int)kind, (uint64_t)frame, &tape, wb_buffer_string(&target),
		    wb_buffer_string(&origin));
	else {
		bind_port_drop(sender, &tape);
		bind_tape_release(&tape);
	}
	wb_buffer_release(&target);
	wb_buffer_release(&origin);

	/* A window of another view with no room for it drops this one message, which its sender's console says. */
	if (status == ENOBUFS && (int)kind == BIND_REMOTE_OPENER) {
		bind_console(sender, BIND_CONSOLE_ERROR, REMOTE_DROPPED);
		status = 0;
	}

	/* A window gone takes no message: nothing happens. */
	if (status == ENOENT)
		status = 0;
	return status;
}

/*
 * targetOrigin(text): the serialized origin a postMessage target origin
 * other than '*' names, checked before the message is written (the
 * sender's for '/', the sender being the window whose script posts;
 * "null" for the file profile, or an opaque sender's).
 */
static int
remote_target_origin(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *sender;
	struct bind_origin origin;
	struct vm_string *text;
	struct vm_string *made;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	sender = bind_window_incumbent(realm);
	if (sender->detached || sender->document == NULL)
		sender = bind_window_of(realm);
	status = bind_to_string(realm, js_argument(args, count, 0), &text);
	if (status == 0)
		status = bind_window_post_origin(realm, sender, text, &origin);
	if (status != 0)
		return status;
	made = vm_string_from_utf8(realm->heap, origin.text, strlen(origin.text));
	if (made == NULL)
		return ENOMEM;
	*result = vm_value_cell(made);
	return 0;
}

/*
 * navigate(kind, frame, url, replace): the window pointed at a URL, resolved against the caller's document.  The caller is
 * the window whose script navigates (HTML's incumbent), which may be another window than the proxy's of the same origin:
 * its document's base URL is the base, and its origin is the navigation's initiator's.  replace is a boolean, or 2 to
 * ask for the same address again (a reload).  Gives false when the caller may not move that window.
 */
static int
remote_navigate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *caller;
	struct wb_buffer text;
	struct wb_buffer page;
	struct wb_buffer href;
	struct net_url base_url;
	struct net_url url;
	double kind;
	double frame;
	double how;
	int replace;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (window->host.remote == NULL || window->detached)
		return 0;
	caller = bind_window_incumbent(realm);
	if (caller->document == NULL)
		caller = window;
	status = vm_to_number(realm, js_argument(args, count, 0), &kind);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 1), &frame);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 3), &how);
	if (status != 0)
		return status;

	/* Replacing the entry, or asking for it again. */
	replace = js_argument(args, count, 3) == VM_VALUE_TRUE;
	if (how == (double)BIND_NAVIGATION_REVALIDATE)
		replace = BIND_NAVIGATION_REVALIDATE;

	/* The URL against the caller's document's base URL (its first HTML <base href>, or its URL). */
	wb_buffer_init(&text);
	wb_buffer_init(&page);
	wb_buffer_init(&href);
	memset(&base_url, 0, sizeof(base_url));
	memset(&url, 0, sizeof(url));
	status = remote_utf8(realm, js_argument(args, count, 2), &text);
	if (status == 0)
		status = bind_document_url(caller->document, 1, &page);
	if (status == 0)
		status = bind_reflection_base(caller->document, &base_url);
	if (status == 0) {
		status = net_url_parse(wb_buffer_string(&text), text.length, &base_url, &url);
		if (status == EINVAL) {
			status = bind_throw_dom(realm, "SyntaxError", "Failed to set the 'href' property on 'Location': The URL is invalid.");
			goto done;
		}
	}
	if (status == 0)
		status = net_url_serialize(&url, 0, &href);
	/* A javascript: URL, and a local file for a page that is not one, navigate nowhere (as windowNavigate). */
	if (status == 0 && (strncmp(wb_buffer_string(&href), "javascript:", 11) == 0 ||
	    (strncmp(wb_buffer_string(&href), "file:", 5) == 0 && strncmp(wb_buffer_string(&page), "file:", 5) != 0)))
		goto done;
	if (status == 0)
		status = window->host.remote->navigate(window->host.remote_context, caller, (int)kind, (uint64_t)frame, wb_buffer_string(&href), replace);
	if (status == ENOENT)
		status = 0;

	/* A window the caller may not move, which the script throws for. */
	if (status == EACCES) {
		*result = VM_VALUE_FALSE;
		status = 0;
	}

	/* A window of another view with no room for the navigation, which the sender's console says. */
	if (status == ENOBUFS && (int)kind == BIND_REMOTE_OPENER) {
		bind_console(caller, BIND_CONSOLE_ERROR, REMOTE_DROPPED);
		status = 0;
	}

done:
	net_url_release(&url);
	net_url_release(&base_url);
	wb_buffer_release(&text);
	wb_buffer_release(&page);
	wb_buffer_release(&href);
	return status;
}

/* info(kind, frame, what): whether the window is closed (1 or 0), or how many frames it has. */
static int
remote_info(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double kind;
	double frame;
	double what;
	int status;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	status = vm_to_number(realm, js_argument(args, count, 0), &kind);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 1), &frame);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 2), &what);
	if (status != 0)
		return status;

	/* A window that reaches none is closed and has none. */
	*result = vm_value_int32((int)what == BIND_REMOTE_CLOSED ? 1 : 0);
	if (window->host.remote == NULL || window->detached)
		return 0;
	*result = vm_value_int32(window->host.remote->info(window->host.remote_context, (int)kind, (uint64_t)frame, (int)what));
	return 0;
}

/*
 * opener(op, number, part): what the window asks of the top-level window of another view a number names (op, a
 * BIND_OPENER_).  CLOSED and MINE give a boolean; DISOWN throws a SecurityError when the tie cannot be ended;
 * CLOSE tells a refusal to the console; URL gives one part (a BIND_LOCATION_) of the address of that window's
 * document, the empty string for a window gone, and a SecurityError for one of another origin.
 */
static int
remote_opener(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *sender;
	double op;
	double number;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The window the script asks through (HTML's incumbent), else the proxy's own. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	sender = bind_window_incumbent(realm);
	if (sender->detached || sender->document == NULL)
		sender = window;
	status = vm_to_number(realm, js_argument(args, count, 0), &op);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 1), &number);
	if (status != 0)
		return status;

	/* The answer's kind follows what is asked. */
	switch ((int)op) {
	case BIND_OPENER_CLOSED:
		status = remote_opener_flag(sender, (int)op, (uint64_t)number, 1, result);
		return status;
	case BIND_OPENER_MINE:
		status = remote_opener_flag(sender, (int)op, (uint64_t)number, 0, result);
		return status;
	case BIND_OPENER_DISOWN:
	case BIND_OPENER_CLOSE:
		status = remote_opener_act(realm, sender, (int)op, (uint64_t)number);
		return status;
	case BIND_OPENER_URL:
		status = remote_opener_url(realm, sender, (uint64_t)number, js_argument(args, count, 2), result);
		return status;
	default:
		break;
	}

	/* Succeeded: nothing to tell. */
	return 0;
}

/* Gives a yes-or-no question's answer; absent is what a window there is none of is answered with. */
static int
remote_opener_flag(
	struct bind_window *sender,
	int op,
	uint64_t number,
	int absent,
	vm_value *result)
{
	uint64_t answer;
	int status;

	/* The answer, or what none is taken for. */
	answer = 0U;
	status = bind_opener_ask(sender, op, number, NULL, &answer);
	if (status == ENOENT) {
		answer = (uint64_t)absent;
		status = 0;
	}
	if (status != 0)
		return status;
	*result = VM_VALUE_FALSE;
	if (answer != 0U)
		*result = VM_VALUE_TRUE;

	/* Succeeded: answered. */
	return 0;
}

/* Ends an opener tie, or asks that a window close, telling the script or the console what was refused. */
static int
remote_opener_act(
	struct vm_realm *realm,
	struct bind_window *sender,
	int op,
	uint64_t number)
{
	uint64_t answer;
	int status;

	/* A window there is none of has nothing to end. */
	answer = 0U;
	status = bind_opener_ask(sender, op, number, NULL, &answer);
	if (status == ENOENT)
		return 0;

	/* A tie that stays throws; a window that stays is told to the console. */
	if (status == EACCES && op == BIND_OPENER_DISOWN) {
		status = bind_throw_dom(realm, "SecurityError", REMOTE_BLOCKED);
		return status;
	}
	if (status == EACCES) {
		bind_console(sender, BIND_CONSOLE_WARN, BIND_UNCLOSABLE);
		return 0;
	}
	if (status != 0)
		return status;

	/* Succeeded: done. */
	return 0;
}

/* Gives one part of the address of the document of the window a number names, of the asking script's origin. */
static int
remote_opener_url(
	struct vm_realm *realm,
	struct bind_window *sender,
	uint64_t number,
	vm_value part_value,
	vm_value *result)
{
	struct wb_buffer address;
	struct wb_buffer part_text;
	struct vm_string *made;
	uint64_t answer;
	double part;
	int status;

	/* Only a part there is. */
	status = vm_to_number(realm, part_value, &part);
	if (status != 0)
		return status;
	if (!(part >= (double)BIND_LOCATION_HREF && part <= (double)BIND_LOCATION_HASH)) {
		status = bind_throw_dom(realm, "SecurityError", REMOTE_BLOCKED);
		return status;
	}

	/* The whole address, read once; a window gone has none, one of another origin none to read. */
	wb_buffer_init(&address);
	wb_buffer_init(&part_text);
	answer = 0U;
	status = bind_opener_ask(sender, BIND_OPENER_URL, number, &address, &answer);
	if (status == EACCES) {
		status = bind_throw_dom(realm, "SecurityError", REMOTE_BLOCKED);
		goto done;
	}
	if (status == ENOENT) {
		status = 0;
		wb_buffer_clear(&address);
	}
	if (status != 0)
		goto done;

	/* The part asked for, cut from it. */
	if (address.length != 0U)
		status = bind_location_text(wb_buffer_string(&address), (int)part, &part_text);
	if (status != 0)
		goto done;
	made = vm_string_from_utf8(realm->heap, wb_buffer_string(&part_text), part_text.length);
	if (made == NULL) {
		status = ENOMEM;
		goto done;
	}
	*result = vm_value_cell(made);

done:
	wb_buffer_release(&part_text);
	wb_buffer_release(&address);
	return status;
}

/*
 * frameAt(kind, frame, index): the index-th frame of the window's parent or top (kind): undefined when there is none, null
 * when it shows no window, the window itself (as the script that asks sees it) when it is the frame the window is in or
 * another frame of the window's agent, else the number that names it.
 */
static int
remote_frame_at(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_window *root;
	struct bind_window *local;
	uint64_t number;
	double kind;
	double frame;
	double index;
	unsigned depth;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = vm_to_number(realm, js_argument(args, count, 0), &kind);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 1), &frame);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 2), &index);
	if (status != 0)
		return status;
	if (window->host.remote == NULL || window->detached || window->host.remote->slot == NULL || index < 0.0)
		return 0;

	/* The embedder's number of the frame. */
	number = 0;
	status = window->host.remote->slot(window->host.remote_context, (int)kind, (uint64_t)frame, (size_t)index, &number);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	if (number == 0) {
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* The frame the window is in is the window of the frame's page. */
	if (window->host.remote->self != NULL && number == window->host.remote->self(window->host.remote_context, BIND_REMOTE_SELF_FRAME)) {
		root = window;
		for (depth = 0; root != NULL && !root->remote_framed && depth < 64U; depth++)
			root = bind_window_frame_parent(root);
		*result = VM_VALUE_NULL;
		if (root == NULL || !root->remote_framed)
			return 0;
		return bind_window_view(realm, bind_window_incumbent(realm), root, result);
	}

	/* One of the window's agent: its window. */
	local = remote_local(window, number);
	if (local != NULL)
		return bind_window_view(realm, bind_window_incumbent(realm), local, result);

	/* Any other: its number. */
	*result = vm_value_number((double)number);
	return 0;
}

/* Reports the top-level window of a frame of a window's own agent that a number names, or NULL when the number is another agent's window's. */
static struct bind_window *
remote_local(
	struct bind_window *window,
	uint64_t number)
{
	struct bind_window *local;

	/* Only the embedder of a frame of another agent knows such a window. */
	if (window->host.remote == NULL || window->host.remote->local == NULL || window->detached)
		return NULL;

	/* One that is gone is no window to show. */
	local = window->host.remote->local(window->host.remote_context, number);
	if (local == NULL || local->detached)
		return NULL;
	return local;
}

/* self(which): what the window is itself (BIND_REMOTE_SELF_PARENT is the top-level window of a frame of another agent's only; else 0). */
static int
remote_self(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double which;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_number(0.0);
	window = bind_window_of(realm);
	status = vm_to_number(realm, js_argument(args, count, 0), &which);
	if (status != 0)
		return status;
	if (window->host.remote == NULL || window->host.remote->self == NULL || window->detached)
		return 0;
	if ((int)which == BIND_REMOTE_SELF_PARENT && !window->remote_framed)
		return 0;
	*result = vm_value_number((double)window->host.remote->self(window->host.remote_context, (int)which));
	return 0;
}

/* parent(): what the window's parent attribute gives, which a page may have replaced. */
static int
remote_parent(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	window = bind_window_of(realm);
	return bind_frame_relative(realm, window, window, 0, result);
}

/* detach(buffer): an ArrayBuffer transferred with a message keeps no bytes. */
static int
remote_detach(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	js_typed_detach(realm->heap, js_argument(args, count, 0));
	return 0;
}

/* detached(buffer): whether an ArrayBuffer was transferred already. */
static int
remote_detached(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value value;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);
	value = js_argument(args, count, 0);
	*result = js_typed_detached(value) || js_typed_view_detached(value) ? VM_VALUE_TRUE : VM_VALUE_FALSE;
	return 0;
}

/*
 * tapeBytes(value): the bytes of an ArrayBuffer or a view, copied into a block
 * of memory of their own for the write that runs in this window (which takes
 * its blocks off the end of the window's list).
 */
static int
remote_tape_bytes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_tape_item item;
	unsigned char *from;
	size_t length;
	int found;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The bytes where they are now; nothing that touches the heap runs until they are copied. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	found = js_typed_bytes(js_argument(args, count, 0), &from, &length);
	if (!found)
		return EINVAL;

	/* The block, which holds a byte even for none, so it has memory to hand to a buffer. */
	memset(&item, 0, sizeof(item));
	item.type = BIND_TAPE_BYTES;
	item.length = length;
	item.bytes = malloc(length == 0 ? 1U : length);
	if (item.bytes == NULL)
		return ENOMEM;
	if (length != 0)
		memcpy(item.bytes, from, length);

	/* Succeeded: the block waits for the write to take it. */
	status = wb_vector_push(&window->bytes_carried, &item);
	if (status != 0) {
		free(item.bytes);
		return status;
	}
	return 0;
}

/* portsCross(): whether the window can carry a port it transfers to another agent (its embedder keeps the ends). */
static int
remote_ports_cross(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window with no embedder's registry keeps its ports where they are. */
	*result = VM_VALUE_FALSE;
	window = bind_window_of(realm);
	if (window->host.remote == NULL || window->host.remote->port_open == NULL)
		return 0;

	/* Succeeded: the ends of a pair can cross. */
	*result = VM_VALUE_TRUE;
	return 0;
}

/* blocked(): the SecurityError a script gets when it reaches into a window of another origin (the function's data is the message). */
static int
remote_blocked(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_string *name;
	vm_value message;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Without the interface it is thrown here (as an Error) instead. */
	window = bind_window_of(realm);
	if (window == NULL || window->prototypes[BIND_DOM_EXCEPTION] == NULL) {
		status = bind_throw_dom(realm, "SecurityError", REMOTE_BLOCKED);
		return status;
	}

	/* Succeeded: the exception, for the caller to throw. */
	name = vm_atom_from_ascii(realm->heap, "SecurityError");
	if (name == NULL)
		return ENOMEM;
	message = js_builtin_callee(realm)->data;
	status = bind_dom_exception(window, name, (struct vm_string *)vm_value_as_cell(message), result);
	return status;
}

/* The window of the document of an element that shows a frame of another agent (NULL when it shows none). */
static struct bind_window *
remote_child_owner(
	struct dom_element *element)
{
	struct bind_window *owner;

	/* The element's document makes and keeps the proxy, while it can. */
	owner = element->node.document->view;
	if (owner == NULL || owner->detached || owner->host.remote == NULL || element->frame_remote == NULL)
		return NULL;

	/* Succeeded: the element's document's window. */
	return owner;
}

/* Makes a proxy of a window of another agent in a window's heap (the prelude run first). */
static int
remote_make(
	struct bind_window *window,
	int kind,
	uint64_t frame,
	vm_value owner,
	vm_value *result)
{
	vm_value args[3];
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 3U; slot++)
		args[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, args, 3U);
	vm_pin_argument(window->realm->heap, &owner);

	/* The maker, run with the window's natives. */
	*result = VM_VALUE_NULL;
	status = bind_remote_ready(window);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	args[0] = vm_value_int32(kind);
	args[1] = vm_value_number((double)frame);
	args[2] = owner;
	status = vm_call(window->realm, vm_value_cell(window->remote_maker), VM_VALUE_UNDEFINED, args, 3, result);
	if (status == VM_THROWN) {
		window->realm->exception = VM_VALUE_UNDEFINED;
		*result = VM_VALUE_NULL;
		return vm_pin_return(window->realm->heap, mark, 0);
	}
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Copies the prelude's tape (an array of plain items) out of the heap.
 *
 * An undefined item of the array is where the next of blocks goes: the tape
 * takes the block's bytes, and the list's item then owns none.  blocks is NULL
 * when the write carries none.  A tape whose marks and blocks are not as many
 * is EINVAL.
 */
int
bind_remote_tape_write(
	struct vm_realm *realm,
	vm_value array,
	struct bind_tape *tape,
	struct wb_vector *blocks)
{
	struct bind_tape_item item;
	struct bind_tape_item *block;
	struct vm_string *string;
	vm_value length_value;
	vm_value value;
	double length;
	size_t placed;
	size_t index;
	size_t at;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &array);
	vm_pin_local(realm->heap, &length_value);
	vm_pin_local(realm->heap, &value);

	/* Its length. */
	if (!vm_value_is_object(array))
		return vm_pin_return(realm->heap, mark, EINVAL);
	status = vm_get(realm, array, vm_value_cell(vm_atom_from_ascii(realm->heap, "length")), &length_value);
	if (status == 0)
		status = vm_to_number(realm, length_value, &length);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (length < 0.0 || length > (double)REMOTE_TAPE_MAX) {
		status = bind_throw_dom(realm, "DataCloneError", "The message is too large to be cloned.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Each item. */
	placed = 0;
	for (index = 0; index < (size_t)length; index++) {
		status = vm_get(realm, array, vm_value_int32((int32_t)index), &value);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		memset(&item, 0, sizeof(item));
		block = NULL;
		if (value == VM_VALUE_UNDEFINED) {
			/* The mark of a block: the next one goes here. */
			if (blocks == NULL || placed >= blocks->count)
				return vm_pin_return(realm->heap, mark, EINVAL);
			block = wb_vector_at(blocks, placed);
			item = *block;
		} else if (value == VM_VALUE_NULL) {
			item.type = BIND_TAPE_NULL;
		} else if (value == VM_VALUE_FALSE) {
			item.type = BIND_TAPE_FALSE;
		} else if (value == VM_VALUE_TRUE) {
			item.type = BIND_TAPE_TRUE;
		} else if (vm_value_is_number(value)) {
			item.type = BIND_TAPE_NUMBER;
			item.number = vm_value_as_number(value);
		} else if (vm_value_is_string(value)) {
			string = (struct vm_string *)vm_value_as_cell(value);
			item.type = BIND_TAPE_STRING;
			item.length = string->length;
			item.units = malloc(item.length == 0 ? 1U : item.length * sizeof(uint16_t));
			if (item.units == NULL)
				return vm_pin_return(realm->heap, mark, ENOMEM);
			for (at = 0; at < item.length; at++)
				item.units[at] = vm_string_at(string, at);
		} else {
			status = remote_tape_held(realm, value, &item);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
		}
		status = wb_vector_push(&tape->items, &item);
		if (status != 0) {
			/* A block's bytes stay the list's; the rest of the item goes here. */
			if (block == NULL)
				free(item.bytes);
			remote_item_release(&item);
			return vm_pin_return(realm->heap, mark, status);
		}

		/* The tape owns a block it took: the list lets go of it at once. */
		if (block != NULL) {
			block->bytes = NULL;
			placed++;
		}
	}

	/* A block with no mark is one the tape lost. */
	if (blocks != NULL && placed != blocks->count)
		return vm_pin_return(realm->heap, mark, EINVAL);

	/* Succeeded: the tape holds the message. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Writes a message out of a window's heap with the window's writer (args are the writer's; an exception it throws is
 * reported in the realm of caller) into a tape whose head the window makes itself: how many ends the writer carried,
 * and their numbers in the order it carried them.  A write that runs inside it (a message the writer sends on the
 * way) takes its own ends and leaves those before it.  The ends carried by a write that fails are closed.  Reports 0,
 * or why not (the tape is empty then).
 */
int
bind_remote_write(
	struct vm_realm *caller,
	struct bind_window *window,
	const vm_value *args,
	unsigned count,
	struct bind_tape *tape)
{
	/* Every message written here is a copy. */
	return remote_write(caller, window, args, count, tape, NULL);
}

/*
 * Writes a message between windows of one heap, whose writer's arguments ask it to keep what it may (the fifth is
 * true): *kept says that the message is to go as it is, with the tape left empty and nothing taken from the sender.
 * Otherwise as bind_remote_write.
 */
int
bind_remote_write_or_keep(
	struct vm_realm *caller,
	struct bind_window *window,
	const vm_value *args,
	unsigned count,
	struct bind_tape *tape,
	int *kept)
{
	/* The writer says which of the two. */
	*kept = 0;
	return remote_write(caller, window, args, count, tape, kept);
}

/* The work of bind_remote_write and, when kept is not NULL, of bind_remote_write_or_keep. */
static int
remote_write(
	struct vm_realm *caller,
	struct bind_window *window,
	const vm_value *args,
	unsigned count,
	struct bind_tape *tape,
	int *kept)
{
	struct vm_realm *realm;
	struct bind_tape_item item;
	struct bind_tape_item *block;
	struct wb_vector blocks;
	struct vm_cell *root;
	vm_value written;
	uint64_t *ids;
	size_t mark;
	size_t first;
	size_t carried;
	size_t index;
	size_t height;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	height = vm_pin_enter(caller->heap);
	vm_pin_local(caller->heap, &written);

	/* The writer, then the ends and the blocks it carried, taken off the lists at once (nothing it runs later can add to them). */
	realm = window->realm;
	mark = window->port_carried.count;
	first = window->bytes_carried.count;
	written = VM_VALUE_UNDEFINED;
	status = vm_call(caller, vm_value_cell(window->remote_write), VM_VALUE_UNDEFINED, args, count, &written);

	/* The blocks are this write's own from here; every way out lets go of those the tape did not take. */
	wb_vector_init(&blocks, sizeof(struct bind_tape_item));
	for (index = first; index < window->bytes_carried.count; index++) {
		block = wb_vector_at(&window->bytes_carried, index);
		if (wb_vector_push(&blocks, block) != 0) {
			free(block->bytes);
			if (status == 0)
				status = ENOMEM;
		}
	}
	if (window->bytes_carried.count > first)
		window->bytes_carried.count = first;

	/* The numbers of the ends, taken off likewise. */
	carried = window->port_carried.count > mark ? window->port_carried.count - mark : 0;
	ids = NULL;
	if (carried != 0) {
		ids = malloc(carried * sizeof(*ids));
		if (ids == NULL) {
			for (index = 0; index < carried; index++) {
				if (window->host.remote != NULL && window->host.remote->port_close != NULL)
					window->host.remote->port_close(window->host.remote_context,
					    *(uint64_t *)wb_vector_at(&window->port_carried, mark + index));
			}
			carried = 0;
			if (status == 0)
				status = ENOMEM;
		} else {
			memcpy(ids, wb_vector_at(&window->port_carried, mark), carried * sizeof(*ids));
		}
	}
	window->port_carried.count = mark;

	/* A writer asked to keep answers null for a message that goes as it is, before it carries anything. */
	if (kept != NULL && status == 0 && written == VM_VALUE_NULL && carried == 0) {
		*kept = 1;
		remote_blocks_release(&blocks);
		vm_pin_leave(caller->heap, height);
		return 0;
	}
	if (status == 0 && carried > REMOTE_PORTS_MAX)
		status = bind_throw_dom(caller, "DataCloneError", "Too many message ports to be cloned.");
	if (status == 0 && !vm_value_is_object(written))
		status = EINVAL;

	/* The head (the ends), then the writer's items, with the blocks in their places. */
	memset(&item, 0, sizeof(item));
	item.type = BIND_TAPE_NUMBER;
	item.number = (double)carried;
	if (status == 0)
		status = wb_vector_push(&tape->items, &item);
	for (index = 0; status == 0 && index < carried; index++) {
		item.number = (double)ids[index];
		status = wb_vector_push(&tape->items, &item);
	}
	if (status == 0) {
		root = NULL;
		status = vm_heap_add_root(realm->heap, &root);
		if (status == 0) {
			root = vm_value_as_cell(written);
			status = bind_remote_tape_write(realm, written, tape, &blocks);
			vm_heap_remove_root(realm->heap, &root);
		}
	}

	/* A write that failed closes what it carried. */
	if (status != 0) {
		for (index = 0; index < carried; index++) {
			if (window->host.remote != NULL && window->host.remote->port_close != NULL)
				window->host.remote->port_close(window->host.remote_context, ids[index]);
		}
		bind_tape_release(tape);
		bind_tape_init(tape);
	}
	free(ids);
	remote_blocks_release(&blocks);

	/* A message there is no memory to copy, or whose tape a page's script spoilt, is one that cannot be cloned. */
	if (status == ENOMEM)
		status = bind_throw_dom(caller, "DataCloneError", "The message could not be cloned: out of memory.");
	else if (status == EINVAL)
		status = bind_throw_dom(caller, "DataCloneError", "The message could not be cloned.");

	/* Gives the slots back. */
	vm_pin_leave(caller->heap, height);

	return status;
}

/* Frees what a write's list of blocks still owns, and the list. */
static void
remote_blocks_release(
	struct wb_vector *blocks)
{
	struct bind_tape_item *block;
	size_t index;

	/* Each block the tape did not take (a taken one has none). */
	for (index = 0; index < blocks->count; index++) {
		block = wb_vector_at(blocks, index);
		free(block->bytes);
	}
	wb_vector_release(blocks);
}

/* Makes an array of a heap of a tape's items, its buffers copies of the tape's bytes: the tape can be read again. */
int
bind_remote_tape_read(
	struct vm_realm *realm,
	const struct bind_tape *tape,
	vm_value *array)
{
	/* Nothing is taken from the tape. */
	return remote_tape_array(realm, tape, NULL, array);
}

/* As bind_remote_tape_read, but the array's buffers take the tape's bytes, which the tape then has no more: it is read once. */
int
bind_remote_tape_take(
	struct vm_realm *realm,
	struct bind_tape *tape,
	vm_value *array)
{
	/* The same tape is the one to take from. */
	return remote_tape_array(realm, tape, tape, array);
}

/* The work of bind_remote_tape_read and, when taken is the tape, of bind_remote_tape_take. */
static int
remote_tape_array(
	struct vm_realm *realm,
	const struct bind_tape *tape,
	struct bind_tape *taken,
	vm_value *array)
{
	const struct bind_tape_item *item;
	struct bind_tape_item *mine;
	struct vm_string *string;
	vm_value value;
	size_t index;
	size_t mark;
	int status;

	/* The array, then each item into it (it is rooted by the caller once made). */
	status = js_builtin_array(realm, NULL, 0, array);
	if (status != 0)
		return status;

	/* A new item's value is bare until the array holds it, and defining it may collect. */
	mark = vm_pin_enter(realm->heap);
	value = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &value);
	for (index = 0; index < tape->items.count; index++) {
		item = wb_vector_at(&tape->items, index);
		switch (item->type) {
		case BIND_TAPE_NULL:
			value = VM_VALUE_NULL;
			break;
		case BIND_TAPE_FALSE:
			value = VM_VALUE_FALSE;
			break;
		case BIND_TAPE_TRUE:
			value = VM_VALUE_TRUE;
			break;
		case BIND_TAPE_NUMBER:
			value = vm_value_number(item->number);
			break;
		case BIND_TAPE_STRING:
			string = vm_string_from_units(realm->heap, item->units, item->length);
			if (string == NULL)
				return vm_pin_return(realm->heap, mark, ENOMEM);
			value = vm_value_cell(string);
			break;
		case BIND_TAPE_BYTES:
			if (taken == NULL) {
				status = js_typed_buffer_from(realm, item->bytes, item->length, &value);
				if (status != 0)
					return vm_pin_return(realm->heap, mark, status);
				break;
			}

			/* The buffer owns the bytes once made; a tape read a second time has none left. */
			mine = wb_vector_at(&taken->items, index);
			if (mine->bytes == NULL)
				return vm_pin_return(realm->heap, mark, EINVAL);
			status = js_typed_buffer_adopt(realm, mine->bytes, mine->length, &value);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			mine->bytes = NULL;
			mine->length = 0;
			break;
		case BIND_TAPE_BITMAP:
		case BIND_TAPE_OFFSCREEN:
		case BIND_TAPE_MODULE:
			status = remote_tape_object(realm, item, &value);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			break;
		default:
			value = VM_VALUE_UNDEFINED;
			break;
		}
		status = vm_object_define(realm->heap, vm_object_of(*array), vm_value_int32((int32_t)index), value, VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the array holds the tape. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes a tape's item of the object the writer put in its array: an
 * ImageBitmap's picture or a WebAssembly.Module's module, held once more, or
 * an OffscreenCanvas's size.  Returns 0, EINVAL for any other value, or
 * ENOMEM.
 */
static int
remote_tape_held(
	struct vm_realm *realm,
	vm_value value,
	struct bind_tape_item *item)
{
	struct bind_image_bitmap *image;
	struct canvas_offscreen *offscreen;
#if VM_HEAP_NEW
	struct wasm_shared_module *shared;
#endif
	int status;

#if VM_HEAP_NEW
	/* A WebAssembly.Module: its module, in the item's own hold, and the origin of the window it is written in. */
	shared = wasm_api_module_of(value);
	if (shared != NULL) {
		item->type = BIND_TAPE_MODULE;
		item->origin = malloc(sizeof(*item->origin));
		if (item->origin == NULL)
			return ENOMEM;
		*item->origin = *bind_window_origin(bind_window_of(realm));
		wasm_shared_module_keep(shared);
		item->module = shared;
		return 0;
	}
#endif

	/* An ImageBitmap: its picture, in the item's own hold. */
	image = bind_image_bitmap_of(value);
	if (image != NULL) {
		item->type = BIND_TAPE_BITMAP;
		item->origin_clean = image->origin_clean;
		item->straight = image->straight;
		item->bitmap = calloc(1U, sizeof(*item->bitmap));
		if (item->bitmap == NULL)
			return ENOMEM;
		status = bind_image_bitmap_picture(realm, image, item->bitmap);
		if (status != 0) {
			free(item->bitmap);
			item->bitmap = NULL;
			return status;
		}
		return 0;
	}

	/* An OffscreenCanvas: only its size goes. */
	offscreen = bind_canvas_offscreen_of(value);
	if (offscreen == NULL)
		return EINVAL;
	item->type = BIND_TAPE_OFFSCREEN;
	item->width = offscreen->width;
	item->height = offscreen->height;
	return 0;
}

/* Lets go of an item's string, picture and module; its bytes are its owner's to free. */
static void
remote_item_release(
	struct bind_tape_item *item)
{
	/* The string, the picture, the module's use and its origin. */
	free(item->units);
	if (item->bitmap != NULL) {
		img_bitmap_release(item->bitmap);
		free(item->bitmap);
	}
#if VM_HEAP_NEW
	wasm_shared_module_release(item->module);
#endif
	free(item->origin);
}

/* Makes the object a tape's picture or module item stands for in a window's heap: 0, EINVAL for a module of another origin, or why not. */
static int
remote_tape_object(
	struct vm_realm *realm,
	const struct bind_tape_item *item,
	vm_value *value)
{
	struct bind_image_bitmap held;
	struct bind_image_bitmap *made;
	struct img_bitmap copy;
#if VM_HEAP_NEW
	const struct bind_origin *reader;
	int same;
#endif
	int status;

#if VM_HEAP_NEW
	/* A module is read only in the origin it was written in; the item goes on holding it. */
	if (item->type == BIND_TAPE_MODULE) {
		reader = bind_window_origin(bind_window_of(realm));
		same = bind_origin_same(item->origin, reader);
		if (!same)
			return EINVAL;
		status = wasm_api_module_copy(realm, item->module, value);
		return status;
	}
#else
	/* The older heap writes no module. */
	if (item->type == BIND_TAPE_MODULE)
		return EINVAL;
#endif

	/* An OffscreenCanvas of the size. */
	if (item->type == BIND_TAPE_OFFSCREEN)
		return bind_canvas_offscreen_make(realm, item->width, item->height, value);

	/* An ImageBitmap of the picture, which the item goes on holding. */
	held.bitmap = *item->bitmap;
	status = bind_image_bitmap_picture(realm, &held, &copy);
	if (status != 0)
		return status;
	status = bind_image_bitmap_make(realm, &copy, item->origin_clean, value);
	if (status != 0)
		return status;
	made = bind_image_bitmap_of(*value);
	made->straight = item->straight;
	return 0;
}

/* A window's origin, serialized. */
static int
remote_origin(
	struct bind_window *window,
	struct wb_buffer *origin)
{
	return wb_buffer_append_string(origin, bind_window_origin(window)->text);
}

/* A value as a string, in UTF-8. */
static int
remote_utf8(
	struct vm_realm *realm,
	vm_value value,
	struct wb_buffer *out)
{
	struct vm_string *string;
	int status;

	/* Its string, then its bytes. */
	status = bind_to_string(realm, value, &string);
	if (status != 0)
		return status;
	return vm_string_to_utf8(string, out);
}
