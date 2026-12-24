# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The self-tests of libbrowser's just-in-time compilers, run with script-core (the script core in a
# console program of its own).  The build's target jit-selftest runs it; by hand it is
#
#   cmake -DPROGRAM=<script-core> -DTESTS=<the tree's tests directory> -DEXPECT_JIT=<ON or OFF>
#       [-DRUNNER=<a command that runs the program, such as wine>] -P jit-selftest.cmake
#
# Each check runs one script of TESTS and passes when the program ends with 0 and writes exactly
# the lines the check names to its standard output.  EXPECT_JIT says whether the program is to have
# the compilers.  The last line written is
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
#
set(CHECKS region none)

# The code memory: code put, sealed, run, flushed and put again, and the commit charge a flush gives back.
set(CHECK_region_SCRIPT browser-jit-selftest-region.js)
set(CHECK_region_ENVIRONMENT)
set(CHECK_region_OUTPUT "region ok\ncommit ok\n")

# No compilers in the program, though the environment asks for them: with a macro assembler this fails.
set(CHECK_none_SCRIPT browser-jit-selftest-none.js)
set(CHECK_none_ENVIRONMENT BROWSER_JIT=1)
set(CHECK_none_OUTPUT "masm -1\nmode 0\n")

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

# No check here runs the compilers' code yet, so that a build said to have them is not reported as tested.
if(EXPECT_JIT)
	message(FATAL_ERROR "jit-selftest: no check runs the compilers' code, and EXPECT_JIT is ${EXPECT_JIT}")
endif()
set(expected no)

# A run that checks nothing does not pass.
list(LENGTH CHECKS count)
if(count EQUAL 0)
	message(FATAL_ERROR "jit-selftest: there is no check to run")
endif()

# Runs each check; the first that fails ends the run.
set(passed 0)
foreach(name IN LISTS CHECKS)
	execute_process(
		COMMAND ${CMAKE_COMMAND} -E env ${CHECK_${name}_ENVIRONMENT}
			${RUNNER} ${PROGRAM} ${TESTS}/${CHECK_${name}_SCRIPT}
		RESULT_VARIABLE result
		OUTPUT_VARIABLE output
		ERROR_VARIABLE errors
		TIMEOUT ${CHECK_TIMEOUT})

	# How the program ended.
	if(NOT result STREQUAL "0")
		message(FATAL_ERROR "jit-selftest: ${name}: the program ended with ${result}, not 0\n"
			"standard output:\n${output}\nstandard error:\n${errors}")
	endif()

	# What it wrote.
	if(NOT output STREQUAL "${CHECK_${name}_OUTPUT}")
		message(FATAL_ERROR "jit-selftest: ${name}: the output is not the expected one\n"
			"expected:\n${CHECK_${name}_OUTPUT}\nstandard output:\n${output}\nstandard error:\n${errors}")
	endif()
	math(EXPR passed "${passed} + 1")
endforeach()

# Every check of the list ran and passed.
if(NOT passed EQUAL count)
	message(FATAL_ERROR "jit-selftest: ${passed} of ${count} checks ran")
endif()
message(NOTICE "jit-selftest: ${passed} checks passed (jit expected: ${expected})")
