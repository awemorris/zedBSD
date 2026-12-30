// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// Appended after testharness.js and a page of the web platform tests for
// "browser --js": prints "PASS name" or "FAIL name -- why" for each test and
// "DONE count status" when the harness is done.

;(function () {
	var say = typeof print === 'function' ? print : console.log;
	add_completion_callback(function (tests, status) {
		tests.forEach(function (t) { say((t.status === 0 ? 'PASS ' : 'FAIL ') + t.name + (t.status === 0 ? '' : ' -- ' + t.message)); });
		say('DONE ' + tests.length + ' ' + status.status + ' ' + (status.message || ''));
	});
	done();
})();
