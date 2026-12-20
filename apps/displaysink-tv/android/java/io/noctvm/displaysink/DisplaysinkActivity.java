/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

package io.noctvm.displaysink;

import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.os.Build;
import android.provider.Settings;
import io.noctvm.keiland.KeilandActivity;

/**
 * DisplaySink's Activity: the one the launchers start.
 *
 * The native library is loaded here, by this application's class loader, so that its JNI_OnLoad
 * finds DisplaySink's Java classes (a native thread's own search cannot).  The Activity tells the
 * native code when it is on the screen and what the device is called; the rest is the native
 * code's.
 */
public class DisplaysinkActivity extends KeilandActivity {
	/** The name shown to the PC when the device has neither a name of its own nor a model. */
	private static final String FALLBACK_NAME = "Android";

	static {
		System.loadLibrary("displaysink");
	}

	@Override
	protected void onKeilandCreated() {
		DisplaysinkBridge.attach(this);
		DisplaysinkBridge.nativeDeviceName(deviceName());
		handleDebugIntent(getIntent());
	}

	@Override
	protected void onStart() {
		super.onStart();
		DisplaysinkBridge.nativeVisible(true);
	}

	@Override
	protected void onStop() {
		DisplaysinkBridge.nativeVisible(false);
		super.onStop();
	}

	@Override
	protected void onNewIntent(Intent intent) {
		super.onNewIntent(intent);
		setIntent(intent);
		handleDebugIntent(intent);
	}

	@Override
	protected void onDestroy() {
		DisplaysinkBridge.detach(this);
		super.onDestroy();
	}

	/** The name the user gave the device, else its model, else a plain word. */
	private String deviceName() {
		String name;

		name = Settings.Global.getString(getContentResolver(), Settings.Global.DEVICE_NAME);
		if (name != null && !name.isEmpty()) {
			return name;
		}
		if (Build.MODEL != null && !Build.MODEL.isEmpty()) {
			return Build.MODEL;
		}
		return FALLBACK_NAME;
	}

	/**
	 * Gives the native code a unicast address to advertise to, when a debuggable build is started
	 * with the extra "adv_to" (a test aid: an emulator's network does not carry broadcasts).
	 */
	private void handleDebugIntent(Intent intent) {
		String address;

		if ((getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) == 0) {
			return;
		}
		if (intent == null) {
			return;
		}
		address = intent.getStringExtra("adv_to");
		if (address == null) {
			return;
		}
		DisplaysinkBridge.nativeAdvertiseTo(address);
	}
}
