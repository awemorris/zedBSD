# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The self-tests of libbrowser's just-in-time compilers, run with script-core (the script core in a
# console program of its own).  The build's target jit-selftest runs it; by hand it is
#
#   cmake -DPROGRAM=<script-core> -DTESTS=<the tree's tests directory> -DEXPECT_JIT=<ON or OFF>
#       [-DUNWIND_TEST=<jit-unwind-test, required with EXPECT_JIT=ON>]
#       [-DRUNNER=<a command that runs the program, such as wine>] -P jit-selftest.cmake
#
# Each check runs one script of TESTS and passes when the program ends with 0 and writes exactly
# the lines the check names to its standard output, or, for a check with more environments, when
# every run ends with 0 and writes the same after the line of the mode in effect.  One check runs a
# program of its own in the place of a script, and what that writes to its standard error, which tells
# what it saw and is not judged, is shown when it passes too.  EXPECT_JIT says whether the program is
# to have the compilers.  The last line written is
#
#   jit-selftest: <the number of checks> checks passed (jit expected: <yes or no>)
#
# and anything else ends with an error: a check that fails, a program that is not there, or a run
# that checks nothing.
#

cmake_minimum_required(VERSION 3.21)

#
# The checks, by name.  A check NAME has
#   CHECK_NAME_SCRIPT       the script, a file of TESTS
#   CHECK_NAME_ENVIRONMENT  the variables of the environment it runs with, a list of NAME=value
#   CHECK_NAME_OUTPUT       what the program is to write, to the byte
# one that is a program of its own has in the place of the script
#   CHECK_NAME_PROGRAM      the program, which is given no argument
# and one that compares three runs has in the place of the output
#   CHECK_NAME_COUNTED      the variables of the second run, which counts what its machine code does
#   CHECK_NAME_RAN          what the second run writes to its standard error when machine code ran, a
#                           regular expression: a function that could not be compiled is interpreted,
#                           and the outputs are the same then too
#   CHECK_NAME_WITHOUT      the variables of the third run, which is to have no compiler on
#
# CHECKS are those of every build, and CHECKS_WITH_JIT those of one that is to have the compilers.
#
set(CHECKS region same)
set(CHECKS_WITH_JIT masm unwind)

# The code memory: code put, sealed, run, flushed and put again, and the commit charge a flush gives back.
set(CHECK_region_SCRIPT browser-jit-selftest-region.js)
set(CHECK_region_ENVIRONMENT)
set(CHECK_region_OUTPUT "region ok\ncommit ok\n")

# A script's own code in machine code, compiled at each function's first call, and in the interpreter.
set(CHECK_same_SCRIPT browser-jit-same.js)
set(CHECK_same_ENVIRONMENT BROWSER_JIT=1 BROWSER_JIT_EAGER=1)
# With BROWSER_JIT_STEP_HIST=1 the machine code counts the C functions it calls for the instructions, and
# the program ends with a line for each instruction: "jit-inside <the heap> <the instruction> <the count>".
# The counting is machine code of its own, which writes the place in the script before each call and so
# hides a write the code itself lacks: only a run without it checks the code that is used.  The
# instruction asked for is one that only the script's outermost code, its largest, has in machine code.
set(CHECK_same_COUNTED ${CHECK_same_ENVIRONMENT} BROWSER_JIT_STEP_HIST=1)
set(CHECK_same_RAN "jit-inside [0-9]+ construct [1-9]")
set(CHECK_same_WITHOUT BROWSER_JIT=0)

# The machine code of each of the macro assembler's operations, run and compared with C.
set(CHECK_masm_SCRIPT browser-jit-selftest-masm.js)
set(CHECK_masm_ENVIRONMENT)
set(CHECK_masm_OUTPUT "masm ok\n")

# A walk of the stack by the system's tables and an exception through the frames of a script's machine
# code; the program turns the compilers on itself.
set(CHECK_unwind_PROGRAM "${UNWIND_TEST}")
set(CHECK_unwind_ENVIRONMENT)
set(CHECK_unwind_OUTPUT "unwind-test: 2 cases passed\n")

# The seconds one check may take.
set(CHECK_TIMEOUT 300)

# The program, the scripts and what to expect are required.
foreach(argument PROGRAM TESTS EXPECT_JIT)
	if(NOT DEFINED ${argument} OR "${${argument}}" STREQUAL "")
		message(FATAL_ERROR "jit-selftest: ${argument} is not given")
	endif()
endforeach()
if(NOT EXISTS "${PROGRAM}")
	message(FATAL_ERROR "jit-selftest: there is no program ${PROGRAM}")
endif()

# So is the test of the unwinding for a program that is to have the compilers.
if(EXPECT_JIT)
	if(NOT DEFINED UNWIND_TEST OR "${UNWIND_TEST}" STREQUAL "")
		message(FATAL_ERROR "jit-selftest: UNWIND_TEST is not given")
	endif()
	if(NOT EXISTS "${UNWIND_TEST}")
		message(FATAL_ERROR "jit-selftest: there is no program ${UNWIND_TEST}")
	endif()
endif()

# The mode the environment that asks for the compilers is to give, as the first line of a comparison.
if(EXPECT_JIT)
	set(expected yes)
	set(mode_with "^mode [1-9][0-9]*\n")
else()
	set(expected no)
	set(mode_with "^mode 0\n")
endif()
set(mode_without "^mode 0\n")

# A build without the compilers has no macro assembler to test.
if(EXPECT_JIT)
	list(APPEND CHECKS ${CHECKS_WITH_JIT})
endif()

# A run that checks nothing does not pass.
list(LENGTH CHECKS count)
if(count EQUAL 0)
	message(FATAL_ERROR "jit-selftest: there is no check to run")
endif()

# Runs a check's script, or its own program, with the variables given after the name, and sets output and
# errors to what it wrote; a program that does not end with 0 ends the run.
function(run_script name)
	if(DEFINED CHECK_${name}_PROGRAM)
		set(command ${CHECK_${name}_PROGRAM})
	else()
		set(command ${PROGRAM} ${TESTS}/${CHECK_${name}_SCRIPT})
	endif()
	execute_process(
		COMMAND ${CMAKE_COMMAND} -E env ${ARGN}
			${RUNNER} ${command}
		RESULT_VARIABLE result
		OUTPUT_VARIABLE output
		ERROR_VARIABLE errors
		TIMEOUT ${CHECK_TIMEOUT})
	if(NOT result STREQUAL "0")
		message(FATAL_ERROR "jit-selftest: ${name}: the program ended with ${result}, not 0\n"
			"standard output:\n${output}\nstandard error:\n${errors}")
	endif()
	set(output "${output}" PARENT_SCOPE)
	set(errors "${errors}" PARENT_SCOPE)
endfunction()

# Takes the line of the mode off a run's output and sets rest to the others; a line that does not match
# the mode, or no other line, ends the run.
function(take_mode name mode output)
	if(NOT output MATCHES "${mode}")
		message(FATAL_ERROR "jit-selftest: ${name}: the mode is not the expected one (${mode})\n"
			"standard output:\n${output}")
	endif()
	string(REGEX REPLACE "${mode}" "" rest "${output}")
	if(rest STREQUAL "")
		message(FATAL_ERROR "jit-selftest: ${name}: nothing was written after the mode")
	endif()
	set(rest "${rest}" PARENT_SCOPE)
endfunction()

# Runs each check; the first that fails ends the run.
set(passed 0)
foreach(name IN LISTS CHECKS)
	run_script(${name} ${CHECK_${name}_ENVIRONMENT})
	if(DEFINED CHECK_${name}_WITHOUT)
		# What the compilers' code writes, after the mode.
		take_mode(${name} "${mode_with}" "${output}")
		set(with "${rest}")

		# The same with the counting, which shows that machine code ran.
		run_script(${name} ${CHECK_${name}_COUNTED})
		take_mode(${name} "${mode_with}" "${output}")
		if(NOT with STREQUAL rest)
			message(FATAL_ERROR "jit-selftest: ${name}: the counting changes the output\n"
				"without the counting:\n${with}\nwith it:\n${rest}")
		endif()
		if(EXPECT_JIT AND NOT errors MATCHES "${CHECK_${name}_RAN}")
			message(FATAL_ERROR "jit-selftest: ${name}: no machine code ran\n"
				"expected on standard error: ${CHECK_${name}_RAN}\nstandard error:\n${errors}")
		endif()

		# The same script without the compilers writes the same, but for the mode.
		run_script(${name} ${CHECK_${name}_WITHOUT})
		take_mode(${name} "${mode_without}" "${output}")
		if(NOT with STREQUAL rest)
			message(FATAL_ERROR "jit-selftest: ${name}: the compilers' code gives another output\n"
				"with the compilers:\n${with}\nwithout:\n${rest}")
		endif()
	elseif(NOT output STREQUAL "${CHECK_${name}_OUTPUT}")
		# What it wrote.
		message(FATAL_ERROR "jit-selftest: ${name}: the output is not the expected one\n"
			"expected:\n${CHECK_${name}_OUTPUT}\nstandard output:\n${output}\nstandard error:\n${errors}")
	elseif(DEFINED CHECK_${name}_PROGRAM)
		message(NOTICE "jit-selftest: ${name}: ended with 0 and wrote:\n${output}${errors}")
	endif()
	math(EXPR passed "${passed} + 1")
endforeach()

# Every check of the list ran and passed.
if(NOT passed EQUAL count)
	message(FATAL_ERROR "jit-selftest: ${passed} of ${count} checks ran")
endif()
message(NOTICE "jit-selftest: ${passed} checks passed (jit expected: ${expected})")
