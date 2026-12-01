/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

package io.noctvm.displaysink;

import android.os.Handler;
import android.os.Looper;
import android.view.WindowManager;

import java.lang.ref.WeakReference;

/**
 * What passes between DisplaySink's Java side and its native code, besides what libkeiland's own
 * bridge carries.
 *
 * The native methods are called from Java's threads and only queue what they are given for the
 * native thread, returning at once.  keepScreenOn is called from the native thread through JNI
 * and returns at once too: the work runs on the main thread.
 */
final class DisplaysinkBridge {
	private static final Handler MAIN = new Handler(Looper.getMainLooper());
	private static WeakReference<DisplaysinkActivity> current = new WeakReference<DisplaysinkActivity>(null);

	private DisplaysinkBridge() {
	}

	/** Remembers the current Activity, whose window the screen's staying on is asked of. */
	static void attach(DisplaysinkActivity activity) {
		current = new WeakReference<DisplaysinkActivity>(activity);
	}

	/** Forgets the Activity if it is still the one remembered. */
	static void detach(DisplaysinkActivity activity) {
		if (current.get() == activity) {
			current = new WeakReference<DisplaysinkActivity>(null);
		}
	}

	/** The device's name, for the advertisement to show. */
	static native void nativeDeviceName(String name);

	/** The Activity is on the screen (true) or has gone from it (false). */
	static native void nativeVisible(boolean visible);

	/** A unicast address (a.b.c.d) the advertisement is also sent to (debuggable builds only). */
	static native void nativeAdvertiseTo(String address);

	/** Keeps the screen on while a PC's picture is shown (true), or lets the system dim it again (false). */
	static void keepScreenOn(final boolean on) {
		MAIN.post(new Runnable() {
			@Override
			public void run() {
				DisplaysinkActivity activity;

				activity = current.get();
				if (activity == null) {
					return;
				}
				if (on) {
					activity.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
				} else {
					activity.getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
				}
			}
		});
	}
}
