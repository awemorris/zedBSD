# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# mikuterm for Android: the terminal (userland/desktop/terminal) on libkeiland's Android layer,
# as one apk.  This file only drives the parts: it has no compiler of its own.  Each ABI's
# native library is built by native/ with the NDK's toolchain, the Java by javac and d8, the
# manifest and the resources by aapt2, and the apk is aligned and signed with the SDK's tools.
# No Gradle.
#
#   cmake -S apps/terminal/android -B build/android -G Ninja \
#     -DANDROID_SDK_ROOT=$HOME/opt/android-sdk -DANDROID_NDK_ROOT=$HOME/opt/android-ndk-r28c
#   cmake --build build/android --target apk
#
# The apk is signed with a debug key made in the build folder unless MIKUTERM_KEYSTORE names one.
#

cmake_minimum_required(VERSION 3.20)
project(mikuterm-android VERSION 0.1.0 LANGUAGES NONE)

get_filename_component(MIKUTERM_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(MIKUTERM_DIR ${CMAKE_CURRENT_SOURCE_DIR})

include(${MIKUTERM_DIR}/cmake/android-sdk.cmake)

set(MIKUTERM_ANDROID_ABIS "arm64-v8a;armeabi-v7a;x86;x86_64;riscv64" CACHE STRING "The ABIs the apk carries")

# For trying the program in parts (each is passed on to the native build): the trial body that
# paints the window one colour, and the connection that shows back what is typed.
option(MIKUTERM_ANDROID_HELLO "Build the trial body of the native thread" OFF)
option(MIKUTERM_ANDROID_ECHO "Open tabs with a connection that shows back what is typed" OFF)

# The version code grows with the version: major * 10000 + minor * 100 + patch.
math(EXPR MIKUTERM_VERSION_CODE
	"${PROJECT_VERSION_MAJOR} * 10000 + ${PROJECT_VERSION_MINOR} * 100 + ${PROJECT_VERSION_PATCH}")

include(ExternalProject)

# One native library for each ABI: native/ is configured by the NDK's toolchain file in its
# own folder, and the stripped library is copied to where the apk's lib/ folder is made.
set(MIKUTERM_APK_DIR ${CMAKE_BINARY_DIR}/apk)
set(MIKUTERM_NATIVE_TARGETS "")
foreach(abi ${MIKUTERM_ANDROID_ABIS})
	ExternalProject_Add(native-${abi}
		SOURCE_DIR ${MIKUTERM_DIR}/native
		BINARY_DIR ${CMAKE_BINARY_DIR}/native/${abi}
		CMAKE_GENERATOR ${CMAKE_GENERATOR}
		CMAKE_ARGS
			-DCMAKE_TOOLCHAIN_FILE=${ANDROID_NDK_TOOLCHAIN_FILE}
			-DANDROID_ABI=${abi}
			-DANDROID_PLATFORM=android-29
			-DCMAKE_BUILD_TYPE=Release
			-DMIKUTERM_ROOT=${MIKUTERM_ROOT}
			-DMIKUTERM_VERSION=${PROJECT_VERSION}
			-DMIKUTERM_ANDROID_HELLO=${MIKUTERM_ANDROID_HELLO}
			-DMIKUTERM_ANDROID_ECHO=${MIKUTERM_ANDROID_ECHO}
		BUILD_ALWAYS ON
		INSTALL_COMMAND
			${CMAKE_COMMAND} -E make_directory ${MIKUTERM_APK_DIR}/lib/${abi}
			COMMAND ${LLVM_STRIP} --strip-unneeded
				-o ${MIKUTERM_APK_DIR}/lib/${abi}/libmikuterm.so
				${CMAKE_BINARY_DIR}/native/${abi}/libmikuterm.so)
	list(APPEND MIKUTERM_NATIVE_TARGETS native-${abi})
endforeach()
add_custom_target(native DEPENDS ${MIKUTERM_NATIVE_TARGETS})

# The Java: the classes of libkeiland's Android layer and of mikuterm, compiled against the
# platform's android.jar.  Each run of javac makes all the classes again.
file(GLOB_RECURSE MIKUTERM_JAVA_SOURCES CONFIGURE_DEPENDS
	${MIKUTERM_ROOT}/apps/libkeiland/android/java/*.java
	${MIKUTERM_DIR}/java/*.java)
set(MIKUTERM_CLASSES_DIR ${CMAKE_BINARY_DIR}/classes)
add_custom_command(
	OUTPUT ${CMAKE_BINARY_DIR}/classes.stamp
	COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUTERM_CLASSES_DIR}
	COMMAND ${JAVAC} --release 11 -classpath ${ANDROID_JAR} -Xlint:all -Werror
		-d ${MIKUTERM_CLASSES_DIR} ${MIKUTERM_JAVA_SOURCES}
	COMMAND ${CMAKE_COMMAND} -E touch ${CMAKE_BINARY_DIR}/classes.stamp
	DEPENDS ${MIKUTERM_JAVA_SOURCES}
	COMMENT "Compiling the Java"
	VERBATIM)
add_custom_target(classes DEPENDS ${CMAKE_BINARY_DIR}/classes.stamp)

# The classes as one dex file, the format the runtime loads.
set(MIKUTERM_DEX_DIR ${CMAKE_BINARY_DIR}/dex)
add_custom_command(
	OUTPUT ${MIKUTERM_DEX_DIR}/classes.dex
	COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUTERM_DEX_DIR}
	COMMAND ${CMAKE_COMMAND} -DCLASSES_DIR=${MIKUTERM_CLASSES_DIR} -DD8=${D8} -DANDROID_JAR=${ANDROID_JAR}
		-DOUT_DIR=${MIKUTERM_DEX_DIR} -P ${MIKUTERM_DIR}/cmake/run-d8.cmake
	DEPENDS ${CMAKE_BINARY_DIR}/classes.stamp ${MIKUTERM_DIR}/cmake/run-d8.cmake
	COMMENT "Making classes.dex"
	VERBATIM)
add_custom_target(dex DEPENDS ${MIKUTERM_DEX_DIR}/classes.dex)

# The program's read-only data (the fonts and their licenses) as the apk's assets; the program
# unpacks it into its own folder when the version in share.version changes.
set(MIKUTERM_SHARE
	"fonts/keiland.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/mahora/Mahora-Regular.ttf"
	"fonts/keiland-bold.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/mahora/Mahora-Bold.ttf"
	"fonts/keiland-mono.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/mahora/Mahora-Mono.ttf"
	"fonts/keiland-fallback-mono.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf"
	"fonts/keiland-fallback.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"
	"fonts/keiland-arabic.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-arabic/NotoSansArabic-Regular.ttf"
	"fonts/keiland-hebrew.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-hebrew/NotoSansHebrew-Regular.ttf"
	"fonts/keiland-thai.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-thai/NotoSansThai-Regular.ttf"
	"fonts/keiland-hangul.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf"
	"fonts/keiland-symbols2.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-symbols2/NotoSansSymbols2-Regular.ttf"
	"fonts/keiland-symbols.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-symbols/NotoSansSymbols-Regular.ttf"
	"fonts/keiland-math.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-math/NotoSansMath-Regular.ttf"
	"fonts/keiland-latin.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans/NotoSans-Regular.ttf"
	"fonts/keiland-yi.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-yi/NotoSansYi-Regular.ttf"
	"fonts/keiland-devanagari.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-devanagari/NotoSansDevanagari-Regular.ttf"
	"fonts/keiland-bengali.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-bengali/NotoSansBengali-Regular.ttf"
	"fonts/keiland-kannada.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-kannada/NotoSansKannada-Regular.ttf"
	"fonts/keiland-canadian.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-canadian-aboriginal/NotoSansCanadianAboriginal-Regular.ttf"
	"fonts/keiland-tibetan.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-serif-tibetan/NotoSerifTibetan-Regular.ttf"
	"fonts/keiland-armenian.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-armenian/NotoSansArmenian-Regular.ttf"
	"fonts/keiland-georgian.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-georgian/NotoSansGeorgian-Regular.ttf"
	"fonts/keiland-ethiopic.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-ethiopic/NotoSansEthiopic-Regular.ttf"
	"fonts/keiland-lao.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-lao/NotoSansLao-Regular.ttf"
	"fonts/keiland-thaana.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-thaana/NotoSansThaana-Regular.ttf"
	"fonts/keiland-cham.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-cham/NotoSansCham-Regular.ttf"
	"fonts/keiland-batak.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-batak/NotoSansBatak-Regular.ttf"
	"fonts/keiland-tai-viet.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tai-viet/NotoSansTaiViet-Regular.ttf"
	"fonts/keiland-tai-le.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tai-le/NotoSansTaiLe-Regular.ttf"
	"fonts/keiland-vai.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-vai/NotoSansVai-Regular.ttf"
	"fonts/keiland-linear-a.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-linear-a/NotoSansLinearA-Regular.ttf"
	"fonts/keiland-tagbanwa.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tagbanwa/NotoSansTagbanwa-Regular.ttf"
	"fonts/keiland-lepcha.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-lepcha/NotoSansLepcha-Regular.ttf"
	"fonts/keiland-pahlavi.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-inscriptional-pahlavi/NotoSansInscriptionalPahlavi-Regular.ttf"
	"fonts/keiland-balinese.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-balinese/NotoSansBalinese-Regular.ttf"
	"fonts/keiland-egyptian.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-egyptian-hieroglyphs/NotoSansEgyptianHieroglyphs-Regular.ttf"
	"fonts/keiland-tamil.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tamil/NotoSansTamil-Regular.ttf"
	"fonts/keiland-telugu.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-telugu/NotoSansTelugu-Regular.ttf"
	"fonts/keiland-gujarati.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-gujarati/NotoSansGujarati-Regular.ttf"
	"fonts/keiland-gurmukhi.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-gurmukhi/NotoSansGurmukhi-Regular.ttf"
	"fonts/keiland-malayalam.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-malayalam/NotoSansMalayalam-Regular.ttf"
	"fonts/keiland-sinhala.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-sinhala/NotoSansSinhala-Regular.ttf"
	"fonts/keiland-oriya.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-oriya/NotoSansOriya-Regular.ttf"
	"licenses/zedBSD-LICENSE.txt=${MIKUTERM_ROOT}/LICENSE"
	"licenses/Unicode-License-V3.txt=${MIKUTERM_ROOT}/userland/base/licenses/browser/Unicode-License-V3"
	"licenses/Mahora-LICENSE.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/mahora/LICENSE.txt"
	"licenses/JetBrainsMono-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/jetbrains-mono/LICENSE.txt"
	"licenses/DroidSansFallback-LICENSE.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/droid-sans-fallback/LICENSE.txt"
	"licenses/NotoSansArabic-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-arabic/LICENSE.txt"
	"licenses/NotoSansHebrew-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-hebrew/LICENSE.txt"
	"licenses/NotoSansThai-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-thai/LICENSE.txt"
	"licenses/GothicA1-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/gothic-a1/LICENSE.txt"
	"licenses/NotoSansSymbols2-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-symbols2/LICENSE.txt"
	"licenses/NotoSansSymbols-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-symbols/LICENSE.txt"
	"licenses/NotoSansMath-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-math/LICENSE.txt"
	"licenses/NotoSans-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans/LICENSE.txt"
	"licenses/NotoSansYi-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-yi/LICENSE.txt"
	"licenses/NotoSansDevanagari-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-devanagari/LICENSE.txt"
	"licenses/NotoSansBengali-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-bengali/LICENSE.txt"
	"licenses/NotoSansKannada-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-kannada/LICENSE.txt"
	"licenses/NotoSansCanadianAboriginal-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-canadian-aboriginal/LICENSE.txt"
	"licenses/NotoSerifTibetan-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-serif-tibetan/LICENSE.txt"
	"licenses/NotoSansArmenian-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-armenian/LICENSE.txt"
	"licenses/NotoSansGeorgian-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-georgian/LICENSE.txt"
	"licenses/NotoSansEthiopic-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-ethiopic/LICENSE.txt"
	"licenses/NotoSansLao-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-lao/LICENSE.txt"
	"licenses/NotoSansThaana-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-thaana/LICENSE.txt"
	"licenses/NotoSansCham-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-cham/LICENSE.txt"
	"licenses/NotoSansBatak-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-batak/LICENSE.txt"
	"licenses/NotoSansTaiViet-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tai-viet/LICENSE.txt"
	"licenses/NotoSansTaiLe-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tai-le/LICENSE.txt"
	"licenses/NotoSansVai-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-vai/LICENSE.txt"
	"licenses/NotoSansLinearA-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-linear-a/LICENSE.txt"
	"licenses/NotoSansTagbanwa-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tagbanwa/LICENSE.txt"
	"licenses/NotoSansLepcha-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-lepcha/LICENSE.txt"
	"licenses/NotoSansInscriptionalPahlavi-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-inscriptional-pahlavi/LICENSE.txt"
	"licenses/NotoSansBalinese-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-balinese/LICENSE.txt"
	"licenses/NotoSansEgyptianHieroglyphs-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-egyptian-hieroglyphs/LICENSE.txt"
	"licenses/NotoSansTamil-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tamil/LICENSE.txt"
	"licenses/NotoSansTelugu-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-telugu/LICENSE.txt"
	"licenses/NotoSansGujarati-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-gujarati/LICENSE.txt"
	"licenses/NotoSansGurmukhi-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-gurmukhi/LICENSE.txt"
	"licenses/NotoSansMalayalam-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-malayalam/LICENSE.txt"
	"licenses/NotoSansSinhala-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-sinhala/LICENSE.txt"
	"licenses/NotoSansOriya-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-oriya/LICENSE.txt"
	"licenses/Unifont-OFL-1.1.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/unifont/LICENSE.txt")

# GNU Unifont, the file of its font directory.
list(APPEND MIKUTERM_SHARE "fonts/unifont.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/unifont/unifont_jp-15.0.06.ttf")
set(MIKUTERM_ASSETS_DIR ${CMAKE_BINARY_DIR}/assets)
set(MIKUTERM_SHARE_SOURCES "")
# The arm64 code of the H.264 decoder includes the NDK clang's <arm_neon.h>, whose permission notice goes with it.
if("arm64-v8a" IN_LIST MIKUTERM_ANDROID_ABIS)
	list(APPEND MIKUTERM_SHARE "licenses/arm_neon-LICENSE.txt=${MIKUTERM_ROOT}/userland/desktop/libmedia/arm_neon-LICENSE")
endif()
foreach(pair IN LISTS MIKUTERM_SHARE)
	string(REGEX REPLACE "^[^=]*=" "" source "${pair}")
	list(APPEND MIKUTERM_SHARE_SOURCES ${source})
endforeach()
add_custom_command(
	OUTPUT ${MIKUTERM_ASSETS_DIR}/share.version
	COMMAND ${CMAKE_COMMAND} "-DFILES=${MIKUTERM_SHARE}" -DOUT=${MIKUTERM_ASSETS_DIR} -DVERSION=${PROJECT_VERSION}
		-P ${MIKUTERM_DIR}/cmake/make-assets.cmake
	DEPENDS ${MIKUTERM_SHARE_SOURCES} ${MIKUTERM_DIR}/cmake/make-assets.cmake
	COMMENT "Making the assets"
	VERBATIM)
add_custom_target(assets DEPENDS ${MIKUTERM_ASSETS_DIR}/share.version)

# The resources, compiled, and the apk that holds the manifest and the resources only.  A debug
# build (the default) makes the apk debuggable.
option(MIKUTERM_DEBUGGABLE "Make the apk debuggable" ON)
set(MIKUTERM_BASE_APK ${CMAKE_BINARY_DIR}/base.apk)
file(GLOB_RECURSE MIKUTERM_RES_FILES CONFIGURE_DEPENDS ${MIKUTERM_DIR}/res/*)
add_custom_command(
	OUTPUT ${CMAKE_BINARY_DIR}/res.zip
	COMMAND ${AAPT2} compile --dir ${MIKUTERM_DIR}/res -o ${CMAKE_BINARY_DIR}/res.zip
	DEPENDS ${MIKUTERM_RES_FILES}
	COMMENT "Compiling the resources"
	VERBATIM)
add_custom_target(res DEPENDS ${CMAKE_BINARY_DIR}/res.zip)

set(MIKUTERM_AAPT2_DEBUG "")
if(MIKUTERM_DEBUGGABLE)
	set(MIKUTERM_AAPT2_DEBUG --debug-mode)
endif()
add_custom_command(
	OUTPUT ${MIKUTERM_BASE_APK}
	COMMAND ${AAPT2} link -I ${ANDROID_JAR} --manifest ${MIKUTERM_DIR}/AndroidManifest.xml
		--min-sdk-version 29 --target-sdk-version 35
		--version-code ${MIKUTERM_VERSION_CODE} --version-name ${PROJECT_VERSION}
		${MIKUTERM_AAPT2_DEBUG} -A ${MIKUTERM_ASSETS_DIR} -o ${MIKUTERM_BASE_APK} ${CMAKE_BINARY_DIR}/res.zip
	DEPENDS ${CMAKE_BINARY_DIR}/res.zip ${MIKUTERM_DIR}/AndroidManifest.xml ${MIKUTERM_ASSETS_DIR}/share.version
	COMMENT "Linking the manifest and the resources"
	VERBATIM)
add_custom_target(base-apk DEPENDS ${MIKUTERM_BASE_APK})

# The apk before signing: the base apk with classes.dex (compressed) and the native libraries
# (stored, so they are mapped from the apk), then aligned so that the libraries start on 16 KB
# boundaries.  These steps always run (they take a moment): the libraries are made by other
# builds that this build cannot see the files of, so the files' times say nothing.
set(MIKUTERM_UNALIGNED_APK ${CMAKE_BINARY_DIR}/unaligned.apk)
set(MIKUTERM_ALIGNED_APK ${CMAKE_BINARY_DIR}/aligned.apk)
add_custom_target(aligned-apk
	COMMAND ${CMAKE_COMMAND} -E copy ${MIKUTERM_BASE_APK} ${MIKUTERM_UNALIGNED_APK}
	COMMAND ${CMAKE_COMMAND} -E copy ${MIKUTERM_DEX_DIR}/classes.dex ${MIKUTERM_APK_DIR}/classes.dex
	COMMAND ${ZIP} -X ${MIKUTERM_UNALIGNED_APK} classes.dex
	COMMAND ${ZIP} -X -0 -r ${MIKUTERM_UNALIGNED_APK} lib
	COMMAND ${ZIPALIGN} -P 16 -f 4 ${MIKUTERM_UNALIGNED_APK} ${MIKUTERM_ALIGNED_APK}
	WORKING_DIRECTORY ${MIKUTERM_APK_DIR}
	DEPENDS ${MIKUTERM_BASE_APK} ${MIKUTERM_DEX_DIR}/classes.dex
	COMMENT "Adding the dex and the native libraries, and aligning"
	VERBATIM)
add_dependencies(aligned-apk native)

include(${MIKUTERM_DIR}/cmake/sign.cmake)

# Putting the apk on a device or emulator and starting it.  MIKUTERM_ADB_SERIAL picks the
# device (empty: adb's only one).
set(MIKUTERM_ADB_SERIAL "" CACHE STRING "The adb serial of the device to install on")
set(MIKUTERM_ADB_DEVICE "")
if(MIKUTERM_ADB_SERIAL)
	set(MIKUTERM_ADB_DEVICE -s ${MIKUTERM_ADB_SERIAL})
endif()
add_custom_target(install-apk
	COMMAND ${ADB} ${MIKUTERM_ADB_DEVICE} install -r ${MIKUTERM_APK}
	DEPENDS apk
	VERBATIM)
add_custom_target(run
	COMMAND ${ADB} ${MIKUTERM_ADB_DEVICE} shell am start -n io.noctvm.mikuterm/.MikutermActivity
	VERBATIM)
