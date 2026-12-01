/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DisplaySink's side of the Java calls: libkeiland's JNI_OnLoad calls
 * keiland_android_app_jni_load once the library is loaded, for the program to
 * register its own native methods and look up its own classes.  The native
 * methods only queue what they are given for M (keiland_post_app) and return;
 * the call into Java (the screen's staying on) is made on M and returns at once
 * too.
 */

#include "apps/libkeiland/android/keiland-android.h"
#include "apps/displaysink-tv-android/jni/displaysink.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The Java class that holds the methods, in the form FindClass takes. */
#define JNI_CLASS	"io/noctvm/displaysink/DisplaysinkBridge"

/* The class as a global reference, and the method M calls (found in JNI_OnLoad, as a native thread's own search does not see the program's classes). */
static jclass jni_class;
static jmethodID jni_keep_screen_on;

static void jni_native_device_name(JNIEnv *env, jclass cls, jstring name);
static void jni_native_visible(JNIEnv *env, jclass cls, jboolean visible);
static void jni_native_advertise_to(JNIEnv *env, jclass cls, jstring address);
static void jni_post_string(JNIEnv *env, uint32_t code, jstring text);

/* The native methods, with the types JNI knows them by. */
static const JNINativeMethod jni_natives[] = {
	{ "nativeDeviceName", "(Ljava/lang/String;)V", (void *)jni_native_device_name },
	{ "nativeVisible", "(Z)V", (void *)jni_native_visible },
	{ "nativeAdvertiseTo", "(Ljava/lang/String;)V", (void *)jni_native_advertise_to }
};

/*
 * Prepares the program's Java class for native calls: registers the native
 * methods of DisplaysinkBridge and finds the method M calls.
 */
jint
keiland_android_app_jni_load(
	JNIEnv *env)
{
	jclass local;
	jint status;

	/* The class, kept. */
	local = (*env)->FindClass(env, JNI_CLASS);
	if (local == NULL)
		return JNI_ERR;
	jni_class = (*env)->NewGlobalRef(env, local);
	(*env)->DeleteLocalRef(env, local);
	if (jni_class == NULL)
		return JNI_ERR;

	/* The native methods reach this file. */
	status = (*env)->RegisterNatives(env, jni_class, jni_natives, sizeof(jni_natives) / sizeof(jni_natives[0]));
	if (status != 0)
		return JNI_ERR;

	/* The method M calls. */
	jni_keep_screen_on = (*env)->GetStaticMethodID(env, jni_class, "keepScreenOn", "(Z)V");
	if (jni_keep_screen_on == NULL)
		return JNI_ERR;

	/* Succeeded. */
	return JNI_OK;
}

/*
 * Asks Java to keep the screen on (on is not 0) or to let the system dim it.
 */
void
ds_keep_screen_on(
	int on)
{
	JNIEnv *env;

	/* Only M calls Java; it has an environment of its own. */
	env = keiland_android_env();
	if (env == NULL)
		return;

	/* The call returns at once: the window's flag is changed on the main thread. */
	(*env)->CallStaticVoidMethod(env, jni_class, jni_keep_screen_on, (jboolean)(on != 0 ? JNI_TRUE : JNI_FALSE));

	/* An exception of the call is not the program's to handle: the screen simply stays as it was. */
	if ((*env)->ExceptionCheck(env)) {
		(*env)->ExceptionClear(env);
	}
}

/* Queues the device's name for M. */
static void
jni_native_device_name(
	JNIEnv *env,
	jclass cls,
	jstring name)
{
	(void)cls;

	/* The name goes to M as a text of its own. */
	jni_post_string(env, DS_POST_NAME, name);
}

/* Queues whether the Activity is on the screen for M. */
static void
jni_native_visible(
	JNIEnv *env,
	jclass cls,
	jboolean visible)
{
	int error;

	(void)env;
	(void)cls;

	/* The flag goes to M as the post's data. */
	error = keiland_post_app(DS_POST_VISIBLE, (void *)(uintptr_t)(visible != JNI_FALSE ? 1U : 0U));
	if (error != 0)
		return;
}

/* Queues the unicast address the advertisement is also sent to for M. */
static void
jni_native_advertise_to(
	JNIEnv *env,
	jclass cls,
	jstring address)
{
	(void)cls;

	/* The address goes to M as a text of its own. */
	jni_post_string(env, DS_POST_ADV_TO, address);
}

/* Copies a Java string as UTF-8 into memory of its own and posts it with a code; M frees it. */
static void
jni_post_string(
	JNIEnv *env,
	uint32_t code,
	jstring text)
{
	const char *chars;
	char *copy;
	int error;

	/* A string to copy. */
	if (text == NULL)
		return;

	/* The characters, as UTF-8. */
	chars = (*env)->GetStringUTFChars(env, text, NULL);
	if (chars == NULL)
		return;

	/* A copy that M owns. */
	copy = strdup(chars);
	(*env)->ReleaseStringUTFChars(env, text, chars);
	if (copy == NULL)
		return;

	/* The copy goes to M; when it cannot be queued it is not wanted. */
	error = keiland_post_app(code, copy);
	if (error != 0)
		free(copy);
}
