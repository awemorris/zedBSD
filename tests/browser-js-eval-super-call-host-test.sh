#!/bin/sh
# Checks on the Linux host that a direct eval's code may call super() where
# the code around the call may: in a derived class's constructor, in the
# arrow functions inside it and in the evals inside those, and nowhere else.
# Last line: browser-js-eval-super-call-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-js-eval-super-call-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-js-eval-super-call}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-js-eval-super-call-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

cat >"$work/cases.js" <<'JS'
let made = 0;
class Base {
  constructor(a, b) {
    made++;
    this.a = a;
    this.b = b;
    this.target = new.target;
  }
  hello() { return "hello " + this.a; }
}
const cases = [
  ["a call", ",1,2", () => {
    class D extends Base { constructor() { eval("super()"); this.d = 2; } }
    const o = new D();
    return [o.a, 1, o.d];
  }],
  ["arguments and the value", "1,2,true", () => {
    class D extends Base { constructor(x) { const r = eval("super(x, 2)"); this.same = r === this; } }
    const o = new D(1);
    return [o.a, o.b, o.same];
  }],
  ["a spread", "4,5", () => {
    class D extends Base { constructor(list) { eval("super(...list)"); } }
    const o = new D([4, 5]);
    return [o.a, o.b];
  }],
  ["new.target", "true", () => {
    class D extends Base { constructor() { eval("super()"); } }
    return new D().target === D;
  }],
  ["this in the code after it", "3,true", () => {
    class D extends Base { constructor() { const r = eval("super(); this.z = 3; this"); this.same = r === this; } }
    const o = new D();
    return [o.z, o.same];
  }],
  ["in an arrow function", "8,true", () => {
    class D extends Base { constructor() { const f = () => eval("super(8)"); const r = f(); this.same = r === this; } }
    const o = new D();
    return [o.a, o.same];
  }],
  ["this in the arrow function after it", "true", () => {
    class D extends Base { constructor() { const r = (() => { eval("super()"); return this; })(); this.same = r === this; } }
    return new D().same;
  }],
  ["an arrow function in the code", "9,true", () => {
    class D extends Base { constructor() { eval("(() => super(9))()"); this.same = true; } }
    const o = new D();
    return [o.a, o.same];
  }],
  ["this in an arrow function in the code", "true,6", () => {
    class D extends Base {
      constructor() {
        const inner = eval("super(); (() => { this.q = 6; return this; })()");
        this.same = inner === this;
      }
    }
    const o = new D();
    return [o.same, o.q];
  }],
  ["this in an arrow function made before the call in the code", "true", () => {
    class D extends Base { constructor() { const same = eval("const get = () => this; super(); get() === this"); this.same = same; } }
    return new D().same;
  }],
  ["an eval in the code", "7,4,true", () => {
    class D extends Base {
      constructor() {
        const r = eval("eval(\"super(7); this.q = 4; this\")");
        this.same = r === this;
      }
    }
    const o = new D();
    return [o.a, o.q, o.same];
  }],
  ["an eval in an arrow function in the code", "11,true", () => {
    class D extends Base { constructor() { eval("(() => eval('super(11)'))()"); this.same = eval("this") === this; } }
    const o = new D();
    return [o.a, o.same];
  }],
  ["a parameter's default", "12,true", () => {
    class D extends Base { constructor(x = eval("super(12)")) { this.same = x === this; } }
    const o = new D();
    return [o.a, o.same];
  }],
  ["a computed key in the constructor", "13,m", () => {
    class D extends Base {
      constructor() {
        class K { [(eval("super(13)"), "m")]() {} }
        this.k = Object.getOwnPropertyNames(K.prototype)[1];
      }
    }
    const o = new D();
    return [o.a, o.k];
  }],
  ["instance fields", "5,6,7,true", () => {
    class D extends Base {
      f = 5;
      #p = 7;
      constructor() { eval("super()"); this.g = this.f + 1; this.h = this.#p; this.own = Object.keys(this).includes("f"); }
    }
    const o = new D();
    return [o.f, o.g, o.h, o.own];
  }],
  ["instance fields with an arrow function", "5,5", () => {
    class D extends Base {
      f = 5;
      constructor() { (() => eval("super()"))(); this.g = this.f; }
    }
    const o = new D();
    return [o.f, o.g];
  }],
  ["super's properties after it", "hello 14", () => {
    class D extends Base { constructor() { const s = eval("super(14); super.hello()"); this.s = s; } }
    return new D().s;
  }],
  ["a try around it", "15,true", () => {
    class D extends Base { constructor() { try { eval("super(15)"); } finally { this.done = true; } } }
    const o = new D();
    return [o.a, o.done];
  }],
  ["a return after it", "16", () => {
    class D extends Base { constructor() { eval("super(16)"); return; } }
    return new D().a;
  }],
  ["super() after an eval without it", "17,18", () => {
    class D extends Base { constructor() { const n = eval("18"); super(17); this.n = n; } }
    const o = new D();
    return [o.a, o.n];
  }],
  ["this after a plain super() in the constructor", "true", () => {
    class D extends Base { constructor() { super(); this.same = eval("this") === this; } }
    return new D().same;
  }],
  ["a plain super() and fields with an eval in the constructor", "5,20,true", () => {
    class D extends Base {
      f = 5;
      constructor() { eval("1"); super(20); this.same = eval("this") === this; }
    }
    const o = new D();
    return [o.f, o.a, o.same];
  }],
  ["evals and arrow functions nested", "19,true", () => {
    class D extends Base {
      constructor() {
        eval("(() => { (() => eval('super(19)'))(); })()");
        this.same = eval("(() => eval('this'))()") === this;
      }
    }
    const o = new D();
    return [o.a, o.same];
  }],
  ["a derived class in the code", "22,21", () => {
    class D extends Base {
      constructor() {
        const e = eval("super(22); class E extends Base { constructor() { eval('super(21)'); } } new E().a");
        this.e = e;
      }
    }
    const o = new D();
    return [o.a, o.e];
  }],
  ["called again after the code's", "ReferenceError,2", () => {
    class D extends Base { constructor() { eval("super()"); super(); } }
    made = 0;
    let name = "none";
    try { new D(); } catch (e) { name = e.name; }
    return [name, made];
  }],
  ["the code's after a call", "ReferenceError,2", () => {
    class D extends Base { constructor() { super(); eval("super()"); } }
    made = 0;
    let name = "none";
    try { new D(); } catch (e) { name = e.name; }
    return [name, made];
  }],
  ["twice in the code", "ReferenceError", () => {
    class D extends Base { constructor() { eval("super(); super()"); } }
    new D();
  }],
  ["again in an eval in an arrow function", "ReferenceError", () => {
    class D extends Base { constructor() { eval("super()"); (() => eval("super()"))(); } }
    new D();
  }],
  ["this before the call", "ReferenceError", () => {
    class D extends Base { constructor() { eval("this; super()"); } }
    new D();
  }],
  ["this in an arrow function before the call", "ReferenceError", () => {
    class D extends Base { constructor() { eval("(() => this)(); super()"); } }
    new D();
  }],
  ["no call at all", "ReferenceError", () => {
    class D extends Base { constructor() { eval("1"); } }
    new D();
  }],
  ["refused: an indirect eval", "SyntaxError", () => {
    class D extends Base { constructor() { (0, eval)("super()"); } }
    new D();
  }],
  ["refused: new Function", "SyntaxError", () => {
    class D extends Base { constructor() { new Function("super()"); } }
    new D();
  }],
  ["refused: a base class's constructor", "SyntaxError", () => {
    class D { constructor() { eval("super()"); } }
    new D();
  }],
  ["refused: an object's method", "SyntaxError", () => {
    ({ m() { eval("super()"); } }).m();
  }],
  ["refused: a method of a derived class", "SyntaxError", () => {
    class D extends Base { m() { eval("super()"); } }
    new D().m();
  }],
  ["refused: a static method of a derived class", "SyntaxError", () => {
    class D extends Base { static m() { eval("super()"); } }
    D.m();
  }],
  ["refused: a function in the constructor", "SyntaxError", () => {
    class D extends Base { constructor() { super(); (function () { eval("super()"); })(); } }
    new D();
  }],
  ["refused: a function in the code", "SyntaxError", () => {
    class D extends Base { constructor() { eval("super(); (function () { super(); })"); } }
    new D();
  }],
  ["refused: a method in the code", "SyntaxError", () => {
    class D extends Base { constructor() { super(); eval("({ m() { eval('super()'); } }).m()"); } }
    new D();
  }],
  ["refused: a field's initializer", "SyntaxError", () => {
    class D extends Base { x = eval("super()"); }
    new D();
  }],
  ["refused: an arrow function in a field's initializer", "SyntaxError", () => {
    class D extends Base { x = (() => eval("super()"))(); }
    new D();
  }],
  ["refused: a field of a class in the code", "SyntaxError", () => {
    class D extends Base { constructor() { eval("super(); class E { y = super() }"); } }
    new D();
  }],
  ["refused: a static block", "SyntaxError", () => {
    class D extends Base { static { eval("super()"); } }
  }],
  ["refused: the top of a script", "SyntaxError", () => {
    eval("super()");
  }],
  ["refused: an arrow function at the top", "SyntaxError", () => {
    (() => eval("super()"))();
  }],
];
for (const [name, want, run] of cases) {
  let got;
  try { got = String(run()); } catch (e) { got = e.name; }
  print("CHK " + name + "|" + got + "|" + want);
}
print("CASES " + cases.length);
JS

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

for lazy in ("0", "1", "2"):
    env = os.environ.copy()
    env["BROWSER_JS_LAZY"] = lazy
    res = subprocess.run([browser, "--js", os.path.join(work, "cases.js")], env=env, capture_output=True, text=True, timeout=30)
    lines = [l[4:] for l in res.stdout.splitlines() if l.startswith("CHK ")]
    count = [int(l[6:]) for l in res.stdout.splitlines() if l.startswith("CASES ")]
    mismatches = [l for l in lines if l.split("|")[1] != l.split("|")[2]]
    ok = res.returncode == 0 and count == [len(lines)] and not mismatches
    print("%s: BROWSER_JS_LAZY=%s: %d/%d ok" % ("ok" if ok else "FAIL", lazy, len(lines) - len(mismatches), len(lines)))
    for l in mismatches:
        print("  mismatch (name|got|want): " + l)
    if not ok:
        failures += 1
        if res.returncode != 0:
            print(res.stderr[-2000:])

if failures == 0:
    print("browser-js-eval-super-call-host-test: PASS")
else:
    print("browser-js-eval-super-call-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
