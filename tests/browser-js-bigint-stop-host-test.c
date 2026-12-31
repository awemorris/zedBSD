/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * BigInt's long loops and the request to end a task: another thread asks
 * while a huge multiplication, power, division, conversion to or from
 * decimal digits, or the compile of a huge literal or key is running; the task
 * must leave with VM_TERMINATED soon, run no catch or finally, and leave
 * the realm usable.  A second group runs the same operations across many
 * of the engine's looks with no request (or a request for a task that
 * ended), where the answers are those of the algebra.
 *
 * Each stopped case prints the time from the request to the return.  A case
 * that does not stop is ended by the alarm.
 */

#include "js/js.h"
#include "js/builtin.h"
#include "js/lazy.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The seconds a case may take before the alarm ends the program. */
#define STOP_CASE_SECONDS	60

/* The most milliseconds from a request to the return of the task. */
#define STOP_LATENCY_MS		2000

/* What the requesting thread needs, and when it asked. */
struct stop_request {
	struct vm_heap *heap;
	uint32_t task;
	unsigned delay_ms;
	int64_t asked_ns;
};

static struct vm_heap *stop_heap;
static struct vm_realm *stop_realm;
static unsigned stop_checks;
static unsigned stop_failures;

static void stop_check(int condition, const char *name, const char *what);
static int64_t stop_now_ns(void);
static void *stop_requester(void *context);
static uint16_t *stop_units(const char *text, size_t length);
static int stop_run(const char *text, size_t length, vm_value *result);
static void stop_case(const char *name, const char *text, size_t length, unsigned delay_ms);
static void stop_operation(const char *name, const char *setup, const char *operation);
static void stop_true(const char *name, const char *script);
static char *stop_literal(const char *before, size_t digits, const char *after, size_t *length);

/*
 * Runs the stopped cases, the compile cases and the unstopped ones.
 */
int
main(
	void)
{
	vm_value result;
	char *source;
	size_t length;
	int64_t started;
	int64_t elapsed_ms;
	int status;

	/* A line at a time, so that what was said stays when the alarm ends the program. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Every function becomes a stub, so that the lazy compile's case is one. */
	js_lazy_set_mode(JS_LAZY_MODE_ALL);

	/* One heap and one realm for every case. */
	status = vm_heap_create(&stop_heap, 0);
	if (status != 0)
		return 2;
	vm_heap_set_stack_base(stop_heap, __builtin_frame_address(0));
	status = vm_realm_create(stop_heap, &stop_realm);
	if (status != 0)
		return 2;
	status = js_install_builtins(stop_realm);
	if (status != 0)
		return 2;

	/* The long loops, one operation each; the operands are made by shifts, which are short. */
	stop_operation("multiply", "var a = (1n << 4000000n) - 1n;", "a * a;");
	stop_operation("power", "var b = (1n << 1000n) - 1n;", "b ** 8000n;");
	stop_operation("divide", "var n = (1n << 4000000n) - 1n, d = (1n << 2000000n) + 1n;", "n / d;");
	stop_operation("remainder", "var n = (1n << 4000000n) - 1n, d = (1n << 2000000n) + 1n;", "n % d;");
	stop_operation("to-string-method", "var a = (1n << 4000000n) - 1n;", "a.toString();");
	stop_operation("to-string-concat", "var a = (1n << 4000000n) - 1n;", "'' + a;");
	stop_operation("from-string", "var s = '9'.repeat(2000000);", "BigInt(s);");
	stop_operation("from-string-compare", "var s = '9'.repeat(2000000);", "1n < s;");

	/* A literal of 2,000,000 digits in a script: the stop arrives during its compile. */
	source = stop_literal("var huge = ", 2000000, "n;", &length);
	if (source == NULL)
		return 2;
	stop_case("compile-literal", source, length, 300);
	free(source);

	/* One that is a property's key, whose decimal numeral the compile makes: of digits, and an accessor's in base 16. */
	source = stop_literal("var o = {", 4000000, "n: 1};", &length);
	if (source == NULL)
		return 2;
	stop_case("compile-key", source, length, 300);
	free(source);
	source = stop_literal("var o = {get 0x", 4000000, "n() {}};", &length);
	if (source == NULL)
		return 2;
	stop_case("compile-accessor-key", source, length, 300);
	free(source);

	/* A short one is what its value is. */
	stop_true("key-value", "Object.keys({0xffffffffffffffffffffn: 1})[0] === '1208925819614629174706175';");

	/* The same in a function compiled at its first call: stopped, then compiled whole by the next call. */
	source = stop_literal("function f() { return ", 300000, "n; }", &length);
	if (source == NULL)
		return 2;
	started = stop_now_ns();
	status = stop_run(source, length, &result);
	elapsed_ms = (stop_now_ns() - started) / 1000000;
	free(source);
	stop_check(status == 0, "lazy-literal", "the function is declared");
	stop_check(elapsed_ms < 1000, "lazy-literal", "the declaration compiles no literal (the function is a stub)");
	stop_case("lazy-literal", "f();", 4, 100);
	stop_true("lazy-literal-again", "var v = f(); v % 1000000n === 999999n && v % 7n === 0n;");

	/* With no request, the answers across many looks are those of the algebra. */
	stop_true("plain-multiply", "var x = (1n << 300000n) - 1n; x * x === (1n << 600000n) - (1n << 300001n) + 1n;");
	stop_true("plain-divide", "var x = (1n << 100000n) - 1n, y = (1n << 40000n) + 12345n; (x * y) / y === x && (x * y) % y === 0n;");
	stop_true("plain-power", "3n ** 100000n === (3n ** 50000n) * (3n ** 50000n);");
	stop_true("plain-to-string", "(10n ** 30000n).toString() === '1' + '0'.repeat(30000);");
	stop_true("plain-from-string", "BigInt('1' + '0'.repeat(30000)) === 10n ** 30000n;");

	/* A request for a task that ended does not end the next one. */
	vm_heap_request_termination(stop_heap, 1U);
	stop_true("plain-stale-request", "var x = (1n << 300000n) - 1n; x * x === (1n << 600000n) - (1n << 300001n) + 1n;");

	/* Everything the realm and the heap hold. */
	vm_realm_destroy(stop_realm);
	vm_heap_destroy(stop_heap);

	/* The result. */
	printf("%u checks, %u failures\n", stop_checks, stop_failures);
	if (stop_failures != 0)
		return 1;

	/* Succeeded: every case passed. */
	return 0;
}

/* Counts one check and says which failed. */
static void
stop_check(
	int condition,
	const char *name,
	const char *what)
{
	stop_checks++;
	if (condition)
		return;
	stop_failures++;
	printf("FAIL %s: %s\n", name, what);
}

/* The monotonic clock in nanoseconds. */
static int64_t
stop_now_ns(
	void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

/* The other thread: waits, then asks the task to end. */
static void *
stop_requester(
	void *context)
{
	struct stop_request *request;
	struct timespec delay;

	request = context;
	delay.tv_sec = request->delay_ms / 1000U;
	delay.tv_nsec = (long)(request->delay_ms % 1000U) * 1000000L;
	nanosleep(&delay, NULL);
	request->asked_ns = stop_now_ns();
	vm_heap_request_termination(request->heap, request->task);
	return NULL;
}

/* A source's bytes (ASCII) as UTF-16 units, or NULL. */
static uint16_t *
stop_units(
	const char *text,
	size_t length)
{
	uint16_t *units;
	size_t index;

	units = malloc(length * sizeof(uint16_t) + 1U);
	if (units == NULL)
		return NULL;
	for (index = 0; index < length; index++)
		units[index] = (uint16_t)(unsigned char)text[index];
	return units;
}

/* Runs a script as one task with no request. */
static int
stop_run(
	const char *text,
	size_t length,
	vm_value *result)
{
	struct js_syntax_error error;
	uint16_t *units;
	int status;

	units = stop_units(text, length);
	if (units == NULL)
		exit(2);
	*result = VM_VALUE_UNDEFINED;
	(void)vm_heap_task_begin(stop_heap);
	status = js_run_script(stop_realm, units, length, 0, result, &error);
	vm_heap_task_end(stop_heap);
	free(units);
	return status;
}

/* Runs a script as one task that another thread asks to end after a delay. */
static void
stop_case(
	const char *name,
	const char *text,
	size_t length,
	unsigned delay_ms)
{
	struct stop_request request;
	struct js_syntax_error error;
	pthread_t thread;
	uint16_t *units;
	vm_value result;
	int64_t returned_ns;
	int64_t latency_ms;
	int status;

	/* The case is named first, so that one the alarm ends is known. */
	printf("case %s\n", name);
	fflush(stdout);
	alarm(STOP_CASE_SECONDS);
	units = stop_units(text, length);
	if (units == NULL)
		exit(2);

	/* The task, and the thread that asks it to end. */
	result = VM_VALUE_UNDEFINED;
	request.heap = stop_heap;
	request.delay_ms = delay_ms;
	request.asked_ns = 0;
	request.task = vm_heap_task_begin(stop_heap);
	if (pthread_create(&thread, NULL, stop_requester, &request) != 0)
		exit(2);
	status = js_run_script(stop_realm, units, length, 0, &result, &error);
	returned_ns = stop_now_ns();
	vm_heap_task_end(stop_heap);
	pthread_join(thread, NULL);
	free(units);
	alarm(0);

	/* The task left because it was asked, and soon after. */
	latency_ms = (returned_ns - request.asked_ns) / 1000000;
	printf("case %s: status %d, %lld us after the request\n", name, status, (long long)((returned_ns - request.asked_ns) / 1000));
	stop_check(status == VM_TERMINATED, name, "the task leaves with VM_TERMINATED");
	stop_check(returned_ns >= request.asked_ns, name, "the work outlasted the delay");
	stop_check(latency_ms < STOP_LATENCY_MS, name, "the task leaves soon after the request");
}

/* Stops one operation inside a try statement, and checks that no catch or finally ran. */
static void
stop_operation(
	const char *name,
	const char *setup,
	const char *operation)
{
	char script[512];
	vm_value result;
	int status;

	/* The operands. */
	status = stop_run(setup, strlen(setup), &result);
	stop_check(status == 0, name, "the operands are made");

	/* The operation. */
	snprintf(script, sizeof(script), "var c = 1; try { %s c = 2; } catch (e) { c = 3; } finally { c = 4; }", operation);
	stop_case(name, script, strlen(script), 300);

	/* The next task finds the realm as the stop left it. */
	stop_true(name, "c === 1;");
}

/* Runs a script whose value must be true. */
static void
stop_true(
	const char *name,
	const char *script)
{
	vm_value result;
	int status;

	alarm(STOP_CASE_SECONDS);
	status = stop_run(script, strlen(script), &result);
	alarm(0);
	stop_check(status == 0 && result == VM_VALUE_TRUE, name, script);
}

/* A source of before, that many nines, and after. */
static char *
stop_literal(
	const char *before,
	size_t digits,
	const char *after,
	size_t *length)
{
	char *source;
	size_t head;
	size_t tail;

	head = strlen(before);
	tail = strlen(after);
	source = malloc(head + digits + tail + 1U);
	if (source == NULL)
		return NULL;
	memcpy(source, before, head);
	memset(source + head, '9', digits);
	memcpy(source + head + digits, after, tail + 1U);
	*length = head + digits + tail;
	return source;
}
