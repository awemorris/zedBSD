/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pages of Settings: the list's groups, each page's name, summary and
 * picture, the word that names it on the command line, the words a search
 * finds it by, and how it is drawn.  Only pages that do something are listed.
 * A summary's {1} is the system's name (se_named).
 */

#include "settings.h"

#include "include/kern/os-name.h"

#include <string.h>

/*
 * The table of pages, indexed by their IDs (enum se_page_id), for the
 * whole run.
 */
const struct se_page se_pages[SE_PAGES] = {
	{ SE_PAGE_HOME, SE_GROUP_NONE, SE_GLYPH_GRID, "Settings", "Change how {1} looks and works.", "home", "home overview all", se_home_draw, NULL, NULL, NULL },
	{ SE_PAGE_WIFI, SE_GROUP_CONNECTIVITY, SE_GLYPH_WIFI, "Wi-Fi", "Join wireless networks and turn the radio on or off.", "wifi", "wifi wireless wlan network ssid join key password", se_wifi_page_draw, se_network_press, se_network_key, NULL },
	{ SE_PAGE_ETHERNET, SE_GROUP_CONNECTIVITY, SE_GLYPH_ETHERNET, "Ethernet", "Wired connections and their addresses.", "ethernet", "ethernet wired lan cable address mac dhcp static router dns", se_ethernet_page_draw, se_wired_press, se_wired_key, NULL },
	{ SE_PAGE_BLUETOOTH, SE_GROUP_CONNECTIVITY, SE_GLYPH_BLUETOOTH, "Bluetooth", "Pair and connect wireless devices.", "bluetooth", "bluetooth pair devices headphones keyboard mouse", se_bluetooth_draw, se_bluetooth_press, NULL, NULL },
	{ SE_PAGE_NETWORK, SE_GROUP_CONNECTIVITY, SE_GLYPH_GLOBE, "Network", "Manage connections and internet settings.", "network", "network internet connection address dns ip usage", se_network_page_draw, se_network_press, se_network_key, NULL },
	{ SE_PAGE_APPEARANCE, SE_GROUP_PERSONALIZATION, SE_GLYPH_PALETTE, "Appearance", "The look of windows and the desktop.", "appearance", "appearance look theme dark light mode transparency opacity glass", se_appearance_draw, se_look_press, NULL, se_look_drag },
	{ SE_PAGE_WALLPAPER, SE_GROUP_PERSONALIZATION, SE_GLYPH_PICTURE, "Wallpaper", "The picture behind your windows.", "wallpaper", "wallpaper background picture desktop", se_wallpaper_draw, se_look_press, NULL, NULL },
	{ SE_PAGE_NOTIFICATIONS, SE_GROUP_PERSONALIZATION, SE_GLYPH_BELL, "Notifications", "Choose which applications may notify you.", "notifications", "notifications alerts banners sign-in codes mail", se_notifications_draw, se_notifications_press, NULL, NULL },
	{ SE_PAGE_APPS, SE_GROUP_PERSONALIZATION, SE_GLYPH_GRID, "Default Apps", "Choose which app opens each kind of file.", "default-apps", "default apps app open with pdf files applications", se_apps_draw, se_apps_press, NULL, NULL },
	{ SE_PAGE_SOUND, SE_GROUP_PERSONALIZATION, SE_GLYPH_SPEAKER, "Sound", "Volume and the sound output.", "sound", "sound volume audio speaker mute", se_sound_draw, se_sound_press, NULL, se_sound_drag },
	{ SE_PAGE_DISPLAY, SE_GROUP_PERSONALIZATION, SE_GLYPH_MONITOR, "Display", "Arrange the displays and set their resolution and brightness.", "display", "display screen resolution monitor scale extend mirror arrange brightness rotation rotate portrait landscape orientation", se_display_draw, se_display_press, NULL, se_display_drag },
	{ SE_PAGE_LANGUAGES, SE_GROUP_PERSONALIZATION, SE_GLYPH_GLOBE, "Languages", "The input method and the display language.", "languages", "languages language input method ime japanese skk english keyboard", se_languages_draw, se_languages_press, NULL, NULL },
	{ SE_PAGE_STORAGE, SE_GROUP_DEVICES, SE_GLYPH_DISK, "Storage", "How the disks and folders are used, and the Trash.", "storage", "storage disk space usage free folder analyze trash empty", se_storage_draw, se_storage_press, NULL, NULL },
	{ SE_PAGE_POWER, SE_GROUP_DEVICES, SE_GLYPH_BATTERY, "Power", "Sleep and the screen.", "power", "power battery sleep screen energy suspend idle lock", se_power_draw, NULL, NULL, se_power_drag },
	{ SE_PAGE_KEYBOARD, SE_GROUP_DEVICES, SE_GLYPH_KEYBOARD, "Keyboard", "Key repeat and the layout.", "keyboard", "keyboard keys repeat layout", se_keyboard_draw, se_input_press, NULL, se_input_drag },
	{ SE_PAGE_MOUSE, SE_GROUP_DEVICES, SE_GLYPH_MOUSE, "Mouse", "Pointer speed, acceleration and scrolling.", "mouse", "mouse pointer speed acceleration scroll wheel natural", se_mouse_draw, se_input_press, NULL, se_input_drag },
	{ SE_PAGE_TOUCHPAD, SE_GROUP_DEVICES, SE_GLYPH_TOUCHPAD, "Touchpad", "Pointer speed, acceleration and scrolling.", "touchpad", "touchpad trackpad pointer speed acceleration scroll natural", se_touchpad_draw, se_input_press, NULL, se_input_drag },
	{ SE_PAGE_PRINTERS, SE_GROUP_DEVICES, SE_GLYPH_PRINTER, "Printers", "Add and manage printers.", "printers", "printers print printer ipp lpd jobs", se_printers_draw, se_printers_press, se_printers_key, NULL },
	{ SE_PAGE_SHARING, SE_GROUP_DEVICES, SE_GLYPH_SHARE, "Sharing", "Remote Login.", "sharing", "sharing share files remote login ssh sshd", se_sharing_draw, se_sharing_press, NULL, NULL },
	{ SE_PAGE_REMOTE_DESKTOP, SE_GROUP_DEVICES, SE_GLYPH_MONITOR, "Remote Desktop", "Connect to this computer over RDP.", "remote-desktop", "remote desktop rdp rdpd screen sharing ntlm", se_remote_desktop_draw, se_remote_desktop_press, se_remote_desktop_key, NULL },
	{ SE_PAGE_DATE_TIME, SE_GROUP_SYSTEM, SE_GLYPH_GLOBE, "Date & Time", "The time zone of this computer.", "date-time", "date time clock time zone timezone region city utc", se_date_time_draw, se_date_time_press, NULL, NULL },
	{ SE_PAGE_USERS, SE_GROUP_SYSTEM, SE_GLYPH_PEOPLE, "Users", "Accounts on this computer.", "users", "users accounts people login password", se_users_draw, se_users_press, se_users_key, NULL },
	{ SE_PAGE_CLOUD, SE_GROUP_SYSTEM, SE_GLYPH_CLOUD, "Cloud", "The accounts you use for mail, calendars and files.", "cloud", "cloud online accounts microsoft outlook exchange google gmail apple icloud onedrive drive calendar mail sign in sync online-accounts \xe5\xa4\x96\xe9\x83\xa8\xe3\x82\xa2\xe3\x82\xab\xe3\x82\xa6\xe3\x83\xb3\xe3\x83\x88 \xe5\x9c\xa8\xe7\xba\xbf\xe8\xb4\xa6\xe6\x88\xb7 cuentas en l\xc3\xadnea comptes en ligne", se_cloud_draw, se_cloud_press, se_cloud_key, NULL },
	{ SE_PAGE_SECURITY_KEYS, SE_GROUP_SYSTEM, SE_GLYPH_LOCK, "Sign-in", "How you sign in to this computer and unlock it.", "security-keys", "security keys key fido2 yubikey passkey pin software sign in sign-in login unlock", se_keys_draw, se_keys_press, NULL, NULL },
	{ SE_PAGE_UPDATES, SE_GROUP_SYSTEM, SE_GLYPH_REFRESH, "Updates", "Keep {1} up to date.", "updates", "updates upgrade version software", se_updates_draw, se_updates_press, NULL, NULL },
	{ SE_PAGE_ABOUT, SE_GROUP_SYSTEM, SE_GLYPH_INFO, "About", "This computer and the version of {1}.", "about", "about version system computer " ZEDBSD_OS_ID " hardware welcome license licenses copyright open source", se_about_draw, se_about_press, se_licenses_key, NULL }
};

/*
 * Fills the system's name into a text of the language: its {1} becomes
 * the build's name of the system (ZEDBSD_OS_NAME), and out, cut to fit
 * and always ended, is returned.  Settings runs on Linux and FreeBSD too,
 * so the words that name the system it belongs to take the build's name
 * instead of the host's os-release.
 */
const char *
se_named(
	char *out,
	size_t size,
	const char *text)
{
	/* The name in its place; a text without a place is copied. */
	(void)kl_tr_format(out, size, text, ZEDBSD_OS_NAME, (const char *)NULL);

	/* The text with the name, as far as it fits. */
	return out;
}

/*
 * Finds the page a word names (the command line's), or NULL when no page
 * has that word.
 */
const struct se_page *
se_page_find(
	const char *word)
{
	unsigned index;
	int differs;

	/* Each page's word. */
	for (index = 0; index < SE_PAGES; index++) {
		differs = strcmp(se_pages[index].word, word);
		if (differs == 0)
			return &se_pages[index];
	}

	/* No page has that word. */
	return NULL;
}
