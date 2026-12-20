# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# A reader of the source lists the tree's sources.mk files keep.  The including build sets
# MIKUSCAPE_ROOT (the tree's top) first.
#
#   mikuscape_make_list(<variable> <file> <NAME>)
#
# Reads the list NAME (the .c files of "NAME := file file \" and its continuation lines) of
# <file> (a path from the tree's top) into <variable>, a CMake list of absolute paths.  A
# reference to a variable the file assigned before ($(LIBBROWSER_DIR), or another list) is
# replaced by its value, as make does.  The build is configured again when the file changes.
#

if(NOT DEFINED MIKUSCAPE_ROOT)
	message(FATAL_ERROR "set MIKUSCAPE_ROOT before including make-lists.cmake")
endif()

function(mikuscape_make_list variable file name)
	file(READ ${MIKUSCAPE_ROOT}/${file} text)
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MIKUSCAPE_ROOT}/${file})
	string(REGEX REPLACE "\\\\\n" " " text "${text}")
	string(REGEX REPLACE "(^|\n)#[^\n]*" "\\1" text "${text}")
	string(REPLACE "\n" ";" lines "${text}")
	foreach(line IN LISTS lines)
		if(line MATCHES "^([A-Za-z0-9_]+)[ \t]*:=[ \t]*(.*)$")
			set(assigned ${CMAKE_MATCH_1})
			set(value "${CMAKE_MATCH_2}")
			while(value MATCHES "\\$\\(([A-Za-z0-9_]+)\\)")
				set(reference ${CMAKE_MATCH_1})
				if(NOT DEFINED make_value_${reference})
					message(FATAL_ERROR "${file}: $(${reference}) is used in ${assigned} before it is assigned")
				endif()
				string(REPLACE "$(${reference})" "${make_value_${reference}}" value "${value}")
			endwhile()
			set(make_value_${assigned} "${value}")
		endif()
	endforeach()
	if(NOT DEFINED make_value_${name})
		message(FATAL_ERROR "${file} has no ${name}")
	endif()
	string(REGEX MATCHALL "[^ \t]+\\.c" files "${make_value_${name}}")
	list(TRANSFORM files PREPEND ${MIKUSCAPE_ROOT}/)
	set(${variable} ${files} PARENT_SCOPE)
endfunction()
