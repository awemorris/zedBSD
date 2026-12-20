# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The signing of the apk, shared by the apps that build with this folder's CMake files.  The
# including project may set ANDROID_SIGN_PREFIX (an upper-case prefix for its variables;
# default MIKUTERM) and ANDROID_SIGN_NAME (a lower-case name for the apk and the debug key;
# default mikuterm) before it includes this file.  The text below says MIKUTERM and mikuterm,
# the defaults, for the prefix and the name.
#
# MIKUTERM_KEYSTORE names the key store to sign with and MIKUTERM_KEY_ALIAS the key in it;
# the store's password is read from the environment variable MIKUTERM_KS_PASS (it is never on
# a command line).  With no key store named, a debug key is made in the build folder, once,
# and the apk is signed with it: such an apk installs for trying the program, and each build
# folder has a key of its own.  The including project names the unsigned, aligned apk in
# MIKUTERM_ALIGNED_APK; the signed apk is MIKUTERM_APK, mikuterm-<version>.apk in the build
# folder.
#

if(NOT DEFINED ANDROID_SIGN_PREFIX)
	set(ANDROID_SIGN_PREFIX MIKUTERM)
endif()
if(NOT DEFINED ANDROID_SIGN_NAME)
	set(ANDROID_SIGN_NAME mikuterm)
endif()
set(sign_prefix ${ANDROID_SIGN_PREFIX})
set(sign_name ${ANDROID_SIGN_NAME})

set(${sign_prefix}_KEYSTORE "" CACHE FILEPATH "The key store to sign the apk with (empty: a debug key in the build folder)")
set(${sign_prefix}_KEY_ALIAS "${sign_name}-debug" CACHE STRING "The key's alias in the key store")

if(${sign_prefix}_KEYSTORE)
	set(${sign_prefix}_SIGN_KEYSTORE ${${sign_prefix}_KEYSTORE})
	set(${sign_prefix}_SIGN_PASS env:${sign_prefix}_KS_PASS)
	set(${sign_prefix}_KEYSTORE_OUTPUT "")
else()
	set(${sign_prefix}_SIGN_KEYSTORE ${CMAKE_BINARY_DIR}/debug.keystore)
	set(${sign_prefix}_SIGN_PASS pass:android)
	set(${sign_prefix}_KEYSTORE_OUTPUT ${${sign_prefix}_SIGN_KEYSTORE})
	add_custom_command(
		OUTPUT ${${sign_prefix}_SIGN_KEYSTORE}
		COMMAND ${KEYTOOL} -genkeypair -keystore ${${sign_prefix}_SIGN_KEYSTORE}
			-alias ${${sign_prefix}_KEY_ALIAS} -keyalg RSA -keysize 2048 -validity 10000
			-storepass android -keypass android -dname "CN=${sign_name} debug"
		COMMENT "Making the debug key"
		VERBATIM)
endif()

set(${sign_prefix}_APK ${CMAKE_BINARY_DIR}/${sign_name}-${PROJECT_VERSION}.apk)
add_custom_target(apk ALL
	COMMAND ${APKSIGNER} sign --ks ${${sign_prefix}_SIGN_KEYSTORE} --ks-key-alias ${${sign_prefix}_KEY_ALIAS}
		--ks-pass ${${sign_prefix}_SIGN_PASS} --v2-signing-enabled true --v3-signing-enabled true
		--out ${${sign_prefix}_APK} ${${sign_prefix}_ALIGNED_APK}
	COMMAND ${APKSIGNER} verify ${${sign_prefix}_APK}
	COMMAND ${CMAKE_COMMAND} -DAPK=${${sign_prefix}_APK} -P ${CMAKE_CURRENT_LIST_DIR}/write-sha256.cmake
	DEPENDS ${${sign_prefix}_KEYSTORE_OUTPUT}
	COMMENT "Signing the apk"
	VERBATIM)
add_dependencies(apk aligned-apk)
