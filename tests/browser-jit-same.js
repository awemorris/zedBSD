/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs what the just-in-time compilers write machine code for, and the C
 * functions that code calls, with the hooks "browser --js" and script-core
 * give a script.  It is run once with the compilers (BROWSER_JIT=1 and
 * BROWSER_JIT_EAGER=1 in the environment) and once without (BROWSER_JIT=0):
 * the first line is the mode in effect, and the others are to be the same
 * (apps/browser/win32/cmake/jit-selftest.cmake).  Each value is also checked
 * against the one the language gives, and the first that differs throws.
 *
 * The operands come in as arguments, so that no value is known before the
 * code runs.  Nothing written depends on the time, on chance or on where the
 * system puts the memory.
 */

/* Writes a value, or throws when it is not the expected one (NaN is itself, and -0 is not 0). */
function check(name, value, expected) {
	if (!Object.is(value, expected))
		throw new Error(name + ": " + value + ", not " + expected);
	print(name + " " + (Object.is(value, -0) ? "-0" : value));
}

/* The arithmetic of two numbers. */
function add(a, b) { return a + b; }
function subtract(a, b) { return a - b; }
function multiply(a, b) { return a * b; }
function divide(a, b) { return a / b; }
function remainder(a, b) { return a % b; }
function negate(a) { return -a; }

/* The bit operations, with the count of a shift in a variable. */
function shiftLeft(a, count) { return a << count; }
function shiftRight(a, count) { return a >> count; }
function shiftRightZero(a, count) { return a >>> count; }
function bits(a, b) { return ((a & b) ^ (a | b)) + ~a; }

/* The comparisons and the truth of a value. */
function less(a, b) { return a < b; }
function lessOrEqual(a, b) { return a <= b; }
function same(a, b) { return a === b; }
function notSame(a, b) { return a !== b; }
function truth(a) { return a ? 1 : 0; }

/* A function that calls itself twice, and one that goes deep. */
function fibonacci(n) { return n < 2 ? n : fibonacci(n - 1) + fibonacci(n - 2); }
function depth(n) { return n === 0 ? 0 : 1 + depth(n - 1); }

/* A function of more arguments than machine registers take. */
function six(a, b, c, d, e, f) { return a + 10 * b + 100 * c + 1000 * d + 10000 * e + 100000 * f; }

/* The sum of the numbers below count, which leaves the 32-bit integers when count is large. */
function sum(count) {
	var total = 0;
	var i;

	for (i = 0; i < count; i++)
		total += i;
	return total;
}

/* A sum of halves: a loop of doubles. */
function halves(count) {
	var total = 0;
	var i;

	for (i = 0; i < count; i++)
		total += i * 0.5;
	return total;
}

/* A constructor, a method, and properties read and written in a loop. */
function Counter(first) {
	this.value = first;
	this.steps = 0;
}

Counter.prototype.step = function (by) {
	this.value += by;
	this.steps++;
	return this;
};

function count(counter, times, by) {
	var i;

	for (i = 0; i < times; i++)
		counter.step(by);
	return counter.value * 1000 + counter.steps;
}

/* Throws from below a number of calls, each of which has a finally. */
function sink(n, passed) {
	try {
		if (n === 0)
			throw new RangeError("bottom");
		sink(n - 1, passed);
	} finally {
		passed.push(n);
	}
}

/* What is caught at the top, with the way it came. */
function rise(n) {
	var passed = [];

	try {
		sink(n, passed);
	} catch (error) {
		return error.name + " " + error.message + " " + passed.join(",");
	}
	return "nothing";
}

/* A loop whose body throws at every third turn and goes on. */
function catches(times) {
	var caught = 0;
	var i;

	for (i = 0; i < times; i++) {
		try {
			if (i % 3 === 0)
				throw i;
		} catch (error) {
			caught += error;
		}
	}
	return caught;
}

print("mode " + jitmode());

check("add", add(7, 5), 12);
check("add leaves int32", add(2147483647, 1), 2147483648);
check("subtract leaves int32", subtract(-2147483648, 1), -2147483649);
check("multiply leaves int32", multiply(65536, 65536), 4294967296);
check("multiply gives -0", multiply(-1, 0), -0);
check("divide", divide(7, 2), 3.5);
check("divide by 0", divide(1, 0), Infinity);
check("divide 0 by 0", divide(0, 0), NaN);
check("remainder", remainder(7, 3), 1);
check("remainder of a negative", remainder(-7, 3), -1);
check("remainder gives -0", remainder(-4, 2), -0);
check("negate", negate(5), -5);
check("negate 0", negate(0), -0);
check("add doubles", add(0.5, 0.25), 0.75);
check("subtract doubles", subtract(0.5, 2), -1.5);
check("multiply doubles", multiply(1.5, -2.5), -3.75);
check("add strings", add("ab", 3), "ab3");

check("shift left", shiftLeft(1, 31), -2147483648);
check("shift left by 32", shiftLeft(3, 32), 3);
check("shift left by 33", shiftLeft(1, 33), 2);
check("shift left by -1", shiftLeft(1, -1), -2147483648);
check("shift right", shiftRight(-8, 1), -4);
check("shift right by 31", shiftRight(-2147483648, 31), -1);
check("shift right with zeros", shiftRightZero(-1, 28), 15);
check("shift right with zeros by 0", shiftRightZero(-1, 0), 4294967295);
check("shift a double", shiftLeft(5.75, 2), 20);
check("bits", bits(12, 10), -7);

check("less", less(1, 2), true);
check("less of doubles", less(2.5, 1.5), false);
check("less of NaN", less(NaN, 1), false);
check("less of strings", less("a", "b"), true);
check("less or equal", lessOrEqual(2, 2), true);
check("same numbers", same(3, 3), true);
check("same 0 and -0", same(0, -0), true);
check("same NaN", same(NaN, NaN), false);
check("same strings", same("abc", add("a", "bc")), true);
check("same of two types", same(1, "1"), false);
check("not same", notSame(null, undefined), true);
check("truth of 0", truth(0), 0);
check("truth of NaN", truth(NaN), 0);
check("truth of an empty string", truth(""), 0);
check("truth of a string", truth("0"), 1);
check("truth of null", truth(null), 0);
check("truth of an object", truth({}), 1);

check("recursion", fibonacci(15), 610);
check("depth", depth(500), 500);
check("six arguments", six(1, 2, 3, 4, 5, 6), 654321);
check("sum", sum(10000), 49995000);
check("sum leaves int32", sum(100000), 4999950000);
check("halves", halves(1000), 249750);
check("properties", count(new Counter(5), 200, 3), 605200);
check("elements", [1, 2, 3, 4, 5].map(function (x) { return multiply(x, x); }).join(","), "1,4,9,16,25");
check("throw", rise(4), "RangeError bottom 0,1,2,3,4");
check("throw in a loop", catches(10), 18);
