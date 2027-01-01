/*
 * How deep JSON nests: what is read, revived and written, and the error of too many levels.
 * A line starts with FAIL where a count is not reached.
 */
var failed = 0;
function tell(passed, text) { if (!passed) failed++; print((passed ? "pass " : "FAIL ") + text); }

/* 4000 levels work; 200000 end with the error of a stack overflow. */
function level(name, run) {
	[4000, 200000].forEach(function (count) {
		var told = "no error";
		try { run(count); } catch (error) { told = error.name + ": " + error.message; }
		tell(told === (count === 4000 ? "no error" : "RangeError: Maximum call stack size exceeded"), name + " " + count + " " + told);
	});
}
function nested(count) { var value = [], index; for (index = 0; index < count; index++) value = [value]; return value; }
level("parse arrays", function (c) { JSON.parse("[".repeat(c) + "]".repeat(c)); });
level("parse objects", function (c) { JSON.parse('{"a":'.repeat(c) + "1" + "}".repeat(c)); });
level("revive", function (c) { JSON.parse("[".repeat(c) + "]".repeat(c), function (key, value) { return value; }); });
tell(JSON.stringify(nested(4000)).length === 8002, "stringify 4000");
var told = "no error";
try { JSON.stringify(nested(20000)); } catch (error) { told = error.name + ": " + error.message; }
tell(told === "RangeError: Maximum call stack size exceeded", "stringify 20000 " + told);
var cycle = []; cycle[0] = cycle; told = "";
try { JSON.stringify(cycle); } catch (error) { told = error.name; }
tell(told === "TypeError", "a cycle is a TypeError");
print(failed === 0 ? "json: PASS" : "json: FAIL " + failed);
