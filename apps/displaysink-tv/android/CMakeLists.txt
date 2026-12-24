# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# DisplaySink for Android: a screen that a PC on the network uses as an extended display, as one
# apk (a phone, a tablet or a TV).  This file only drives the parts: it has no compiler of its
# own.  Each ABI's native library is built by native/ with the NDK's toolchain, the Java by
# javac and d8, the manifest and the resources by aapt2, and the apk is aligned and signed with
# the SDK's tools.  No Gradle.  The build's pieces are mikuterm's Android build's (apps/terminal/android).
#
#   cmake -S apps/displaysink-tv/android -B build/displaysink -G Ninja \
#     -DANDROID_SDK_ROOT=$HOME/opt/android-sdk -DANDROID_NDK_ROOT=$HOME/opt/android-ndk-r28c
#   cmake --build build/displaysink --target apk
#
# The apk is signed with a debug key made in the build folder unless DISPSINK_KEYSTORE names one.
#

cmake_minimum_required(VERSION 3.20)
project(displaysink-android VERSION 0.1.0 LANGUAGES NONE)

get_filename_component(DISPSINK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(DISPSINK_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(TERMINAL_ANDROID_DIR ${DISPSINK_ROOT}/apps/terminal/android)

include(${TERMINAL_ANDROID_DIR}/cmake/android-sdk.cmake)

set(DISPSINK_ANDROID_ABIS "arm64-v8a;armeabi-v7a;x86;x86_64;riscv64" CACHE STRING "The ABIs the apk carries")

# A debug build (the default) makes the apk debuggable, which also lets it take the extra "adv_to"
# of the intent that starts it (a test aid).  A release build is made with this OFF.
option(DISPSINK_DEBUGGABLE "Make the apk debuggable" ON)

# The version code grows with the version: major * 10000 + minor * 100 + patch.
math(EXPR DISPSINK_VERSION_CODE
	"${PROJECT_VERSION_MAJOR} * 10000 + ${PROJECT_VERSION_MINOR} * 100 + ${PROJECT_VERSION_PATCH}")

include(ExternalProject)

# One native library for each ABI: native/ is configured by the NDK's toolchain file in its
# own folder, and the stripped library is copied to where the apk's lib/ folder is made.
set(DISPSINK_APK_DIR ${CMAKE_BINARY_DIR}/apk)
set(DISPSINK_NATIVE_TARGETS "")
foreach(abi ${DISPSINK_ANDROID_ABIS})
	ExternalProject_Add(native-${abi}
		SOURCE_DIR ${DISPSINK_DIR}/native
		BINARY_DIR ${CMAKE_BINARY_DIR}/native/${abi}
		CMAKE_GENERATOR ${CMAKE_GENERATOR}
		CMAKE_ARGS
			-DCMAKE_TOOLCHAIN_FILE=${ANDROID_NDK_TOOLCHAIN_FILE}
			-DANDROID_ABI=${abi}
			-DANDROID_PLATFORM=android-29
			-DCMAKE_BUILD_TYPE=Release
			-DDISPSINK_ROOT=${DISPSINK_ROOT}
			-DDISPSINK_VERSION=${PROJECT_VERSION}
		BUILD_ALWAYS ON
		INSTALL_COMMAND
			${CMAKE_COMMAND} -E make_directory ${DISPSINK_APK_DIR}/lib/${abi}
			COMMAND ${LLVM_STRIP} --strip-unneeded
				-o ${DISPSINK_APK_DIR}/lib/${abi}/libdisplaysink.so
				${CMAKE_BINARY_DIR}/native/${abi}/libdisplaysink.so)
	list(APPEND DISPSINK_NATIVE_TARGETS native-${abi})
endforeach()
add_custom_target(native DEPENDS ${DISPSINK_NATIVE_TARGETS})

# The Java: the classes of libkeiland's Android layer and of DisplaySink, compiled against the
# platform's android.jar.  Each run of javac makes all the classes again.
file(GLOB_RECURSE DISPSINK_JAVA_SOURCES CONFIGURE_DEPENDS
	${DISPSINK_ROOT}/apps/libkeiland/android/java/*.java
	${DISPSINK_DIR}/java/*.java)
set(DISPSINK_CLASSES_DIR ${CMAKE_BINARY_DIR}/classes)
add_custom_command(
	OUTPUT ${CMAKE_BINARY_DIR}/classes.stamp
	COMMAND ${CMAKE_COMMAND} -E make_directory ${DISPSINK_CLASSES_DIR}
	COMMAND ${JAVAC} --release 11 -classpath ${ANDROID_JAR} -Xlint:all -Werror
		-d ${DISPSINK_CLASSES_DIR} ${DISPSINK_JAVA_SOURCES}
	COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_BINARY_DIR}/classes.stamp
	DEPENDS ${DISPSINK_JAVA_SOURCES}
	COMMENT "Compiling the Java"
	VERBATIM)
add_custom_target(classes DEPENDS ${CMAKE_BINARY_DIR}/classes.stamp)

# The classes as one dex file, the format the runtime loads.
set(DISPSINK_DEX_DIR ${CMAKE_BINARY_DIR}/dex)
add_custom_command(
	OUTPUT ${DISPSINK_DEX_DIR}/classes.dex
	COMMAND ${CMAKE_COMMAND} -E make_directory ${DISPSINK_DEX_DIR}
	COMMAND ${CMAKE_COMMAND} -DCLASSES_DIR=${DISPSINK_CLASSES_DIR} -DD8=${D8} -DANDROID_JAR=${ANDROID_JAR}
		-DOUT_DIR=${DISPSINK_DEX_DIR} -P ${TERMINAL_ANDROID_DIR}/cmake/run-d8.cmake
	DEPENDS ${CMAKE_BINARY_DIR}/classes.stamp ${TERMINAL_ANDROID_DIR}/cmake/run-d8.cmake
	COMMENT "Making classes.dex"
	VERBATIM)
add_custom_target(dex DEPENDS ${DISPSINK_DEX_DIR}/classes.dex)

# The program's read-only data (the fonts and their licenses) as the apk's assets; the program
# unpacks it into its own folder when the version in share.version changes.
set(DISPSINK_SHARE
	"fonts/keiland.ttf=${DISPSINK_ROOT}/userland/desktop/fonts/mahora/Mahora-Regular.ttf"
	"fonts/keiland-bold.ttf=${DISPSINK_ROOT}/userland/desktop/fonts/mahora/Mahora-Bold.ttf"
	"fonts/keiland-fallback.ttf=${DISPSINK_ROOT}/userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"
	"licenses/zedBSD-LICENSE.txt=${DISPSINK_ROOT}/LICENSE"
	"licenses/Mahora-LICENSE.txt=${DISPSINK_ROOT}/userland/desktop/fonts/mahora/LICENSE.txt"
	"licenses/DroidSansFallback-LICENSE.txt=${DISPSINK_ROOT}/userland/desktop/fonts/droid-sans-fallback/LICENSE.txt"
	"licenses/BearSSL-LICENSE.txt=${DISPSINK_ROOT}/userland/base/libcrypto/BearSSL-LICENSE"
	"licenses/FreeType-FTL.txt=${DISPSINK_ROOT}/userland/desktop/libtruetype/FTL.TXT"
	"licenses/FreeType-NOTICE.txt=${DISPSINK_ROOT}/userland/desktop/libtruetype/FreeType-NOTICE")
set(DISPSINK_ASSETS_DIR ${CMAKE_BINARY_DIR}/assets)
set(DISPSINK_SHARE_SOURCES "")
# The arm64 code of the H.264 decoder includes the NDK clang's <arm_neon.h>, whose permission notice goes with it.
if("arm64-v8a" IN_LIST DISPSINK_ANDROID_ABIS)
	list(APPEND DISPSINK_SHARE "licenses/arm_neon-LICENSE.txt=${DISPSINK_ROOT}/userland/desktop/libmedia/arm_neon-LICENSE")
endif()
foreach(pair IN LISTS DISPSINK_SHARE)
	string(REGEX REPLACE "^[^=]*=" "" source "${pair}")
	list(APPEND DISPSINK_SHARE_SOURCES ${source})
endforeach()
add_custom_command(
	OUTPUT ${DISPSINK_ASSETS_DIR}/share.version
	COMMAND ${CMAKE_COMMAND} "-DFILES=${DISPSINK_SHARE}" -DOUT=${DISPSINK_ASSETS_DIR} -DVERSION=${PROJECT_VERSION}
		-P ${TERMINAL_ANDROID_DIR}/cmake/make-assets.cmake
	DEPENDS ${DISPSINK_SHARE_SOURCES} ${TERMINAL_ANDROID_DIR}/cmake/make-assets.cmake
	COMMENT "Making the assets"
	VERBATIM)
add_custom_target(assets DEPENDS ${DISPSINK_ASSETS_DIR}/share.version)

# The resources, compiled, and the apk that holds the manifest and the resources only.
set(DISPSINK_BASE_APK ${CMAKE_BINARY_DIR}/base.apk)
file(GLOB_RECURSE DISPSINK_RES_FILES CONFIGURE_DEPENDS ${DISPSINK_DIR}/res/*)
add_custom_command(
	OUTPUT ${CMAKE_BINARY_DIR}/res.zip
	COMMAND ${AAPT2} compile --dir ${DISPSINK_DIR}/res -o ${CMAKE_BINARY_DIR}/res.zip
	DEPENDS ${DISPSINK_RES_FILES}
	COMMENT "Compiling the resources"
	VERBATIM)
add_custom_target(res DEPENDS ${CMAKE_BINARY_DIR}/res.zip)

set(DISPSINK_AAPT2_DEBUG "")
if(DISPSINK_DEBUGGABLE)
	set(DISPSINK_AAPT2_DEBUG --debug-mode)
endif()
add_custom_command(
	OUTPUT ${DISPSINK_BASE_APK}
	COMMAND ${AAPT2} link -I ${ANDROID_JAR} --manifest ${DISPSINK_DIR}/AndroidManifest.xml
		--min-sdk-version 29 --target-sdk-version 35
		--version-code ${DISPSINK_VERSION_CODE} --version-name ${PROJECT_VERSION}
		${DISPSINK_AAPT2_DEBUG} -A ${DISPSINK_ASSETS_DIR} -o ${DISPSINK_BASE_APK} ${CMAKE_BINARY_DIR}/res.zip
	DEPENDS ${CMAKE_BINARY_DIR}/res.zip ${DISPSINK_DIR}/AndroidManifest.xml ${DISPSINK_ASSETS_DIR}/share.version
	COMMENT "Linking the manifest and the resources"
	VERBATIM)
add_custom_target(base-apk DEPENDS ${DISPSINK_BASE_APK})

# The apk before signing: the base apk with classes.dex (compressed) and the native libraries
# (stored, so they are mapped from the apk), then aligned so that the libraries start on 16 KB
# boundaries.  These steps always run (they take a moment): the libraries are made by other
# builds that this build cannot see the files of, so the files' times say nothing.
set(DISPSINK_UNALIGNED_APK ${CMAKE_BINARY_DIR}/unaligned.apk)
set(DISPSINK_ALIGNED_APK ${CMAKE_BINARY_DIR}/aligned.apk)
add_custom_target(aligned-apk
	COMMAND ${CMAKE_COMMAND} -E copy ${DISPSINK_BASE_APK} ${DISPSINK_UNALIGNED_APK}
	COMMAND ${CMAKE_COMMAND} -E copy ${DISPSINK_DEX_DIR}/classes.dex ${DISPSINK_APK_DIR}/classes.dex
	COMMAND ${ZIP} -X ${DISPSINK_UNALIGNED_APK} classes.dex
	COMMAND ${ZIP} -X -0 -r ${DISPSINK_UNALIGNED_APK} lib
	COMMAND ${ZIPALIGN} -P 16 -f 4 ${DISPSINK_UNALIGNED_APK} ${DISPSINK_ALIGNED_APK}
	WORKING_DIRECTORY ${DISPSINK_APK_DIR}
	DEPENDS ${DISPSINK_BASE_APK} ${DISPSINK_DEX_DIR}/classes.dex
	COMMENT "Adding the dex and the native libraries, and aligning"
	VERBATIM)
add_dependencies(aligned-apk native)

# The signing is mikuterm's, with this app's prefix and name: DISPSINK_KEYSTORE, DISPSINK_KEY_ALIAS and the
# environment variable DISPSINK_KS_PASS; the apk is displaysink-<version>.apk.
set(ANDROID_SIGN_PREFIX DISPSINK)
set(ANDROID_SIGN_NAME displaysink)
include(${TERMINAL_ANDROID_DIR}/cmake/sign.cmake)

# Putting the apk on a device or emulator and starting it.  DISPSINK_ADB_SERIAL picks the
# device (empty: adb's only one).
set(DISPSINK_ADB_SERIAL "" CACHE STRING "The adb serial of the device to install on")
set(DISPSINK_ADB_DEVICE "")
if(DISPSINK_ADB_SERIAL)
	set(DISPSINK_ADB_DEVICE -s ${DISPSINK_ADB_SERIAL})
endif()
add_custom_target(install-apk
	COMMAND ${ADB} ${DISPSINK_ADB_DEVICE} install -r ${DISPSINK_APK}
	DEPENDS apk
	VERBATIM)
add_custom_target(run
	COMMAND ${ADB} ${DISPSINK_ADB_DEVICE} shell am start -n io.noctvm.displaysink/.DisplaysinkActivity
	VERBATIM)
