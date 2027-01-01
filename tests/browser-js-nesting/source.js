/*
 * How deep a source and a pattern may nest: 1000 levels of each form, and the error of far too many.
 * A line starts with FAIL where a count is not reached.
 */
var failed = 0;
function tell(passed, text) { if (!passed) failed++; print((passed ? "pass " : "FAIL ") + text); }

function repeat(text, count) { return text.repeat(count); }

/* 1000 levels compile; 1000000 end with an error of the parse, not with the program. */
function form(name, make, error) {
	[1000, 1000000].forEach(function (count) {
		var told = "no error", wanted = count === 1000 ? "no error" : error;
		try { make(count); } catch (caught) { told = caught.name; }
		tell(told === wanted, name + " " + count + " " + told);
	});
}
form("elseIf", function (c) { Function("x", "if (x === -1) return 0;" + repeat(" else if (x === -2) return 1;", c)); }, "RangeError");
form("parentheses", function (c) { Function("x", "return " + repeat("(", c) + "1" + repeat(")", c)); }, "RangeError");
form("arrays", function (c) { Function("x", "return " + repeat("[", c) + "1" + repeat("]", c)); }, "RangeError");
form("objects", function (c) { Function("x", "return " + repeat("{a:", c) + "1" + repeat("}", c)); }, "RangeError");
form("blocks", function (c) { Function("x", repeat("{", c) + repeat("}", c)); }, "RangeError");
form("functions", function (c) { Function("x", repeat("(function(){", c) + repeat("})", c)); }, "RangeError");
form("ifs", function (c) { Function("x", repeat("if (x) ", c) + ";"); }, "RangeError");
form("assignments", function (c) { Function("x", repeat("x = ", c) + "1;"); }, "RangeError");
form("arrows", function (c) { Function("x", "return " + repeat("a => ", c) + "1;"); }, "RangeError");
form("templates", function (c) { Function("x", "return " + repeat("`${", c) + "1" + repeat("}`", c)); }, "RangeError");
form("conditional", function (c) { Function("x", "return " + repeat("x === 1 ? 2 : ", c) + "3;"); }, "RangeError");
form("unary", function (c) { Function("x", "return " + repeat("- ", c) + "1;"); }, "RangeError");
form("groups", function (c) { new RegExp(repeat("(", c) + "a" + repeat(")", c)); }, "SyntaxError");
form("lookaheads", function (c) { new RegExp(repeat("(?=", c) + "a" + repeat(")", c)); }, "SyntaxError");
form("classes", function (c) { new RegExp(repeat("[", c) + "a" + repeat("]", c), "v"); }, "SyntaxError");
form("literal", function (c) { Function("return /" + repeat("(", c) + "a" + repeat(")", c) + "/"); }, "SyntaxError");
print(failed === 0 ? "source: PASS" : "source: FAIL " + failed);
