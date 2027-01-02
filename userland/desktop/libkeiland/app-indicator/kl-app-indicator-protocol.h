/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wire of Keiland's application indicators: the opcodes of
 * kl_app_indicator_manager_v1 and kl_app_indicator_v1, the values their
 * requests and events carry, and the limits they keep to.  The compositor
 * serves them and libkeiland speaks them; both include this header and
 * neither the other's code.  The shape of the protocol, as XML:
 *
 * <protocol name="kl_app_indicator_v1">
 *   <interface name="kl_app_indicator_manager_v1" version="1">
 *     <enum name="error">
 *       <entry name="invalid_value" value="0"/>  <!-- a string or a shape out of the limits -->
 *       <entry name="too_many" value="1"/>       <!-- more than 4 live indicators of one client -->
 *     </enum>
 *     <request name="destroy" type="destructor"/>                <!-- its indicators live on -->
 *     <request name="create">
 *       <arg name="id" type="new_id" interface="kl_app_indicator_v1"/>
 *       <arg name="app_id" type="string"/>                       <!-- 1..63 bytes: names the application -->
 *     </request>
 *   </interface>
 *   <interface name="kl_app_indicator_v1" version="1">
 *     <enum name="error">
 *       <entry name="invalid_value" value="0"/>
 *       <entry name="invalid_menu" value="1"/>                   <!-- not an xdg_menu_v1 of this client -->
 *       <entry name="incomplete" value="2"/>                     <!-- the first commit without a title or a shape -->
 *     </enum>
 *     <enum name="reason"><entry name="full" value="1"/></enum>
 *     <request name="destroy" type="destructor"/>
 *     <request name="set_title"><arg name="title" type="string"/></request>         <!-- 1..127 bytes of UTF-8 -->
 *     <request name="set_shape"><arg name="coverage" type="array"/></request>       <!-- exactly 48 x 48 bytes, a byte a pixel, rows from the top -->
 *     <request name="set_menu"><arg name="menu" type="object" interface="xdg_menu_v1" allow-null="true"/></request>
 *     <request name="set_attention"><arg name="on" type="uint"/></request>          <!-- 0 or 1 -->
 *     <request name="commit"/>
 *     <event name="chosen"><arg name="item" type="uint"/><arg name="action" type="uint"/><arg name="serial" type="uint"/></event>
 *     <event name="menu_closed"/>
 *     <event name="pressed"><arg name="serial" type="uint"/></event>                <!-- pressed with no menu to show -->
 *     <event name="refused"><arg name="reason" type="uint"/></event>                <!-- nothing shows; destroy it -->
 *   </interface>
 * </protocol>
 *
 * The state is in two steps: set_* requests are only remembered, and commit
 * makes them appear together.  Nothing shows before the first commit, which
 * needs a title and a shape.
 */

#ifndef KEILAND_KL_APP_INDICATOR_PROTOCOL_H
#define KEILAND_KL_APP_INDICATOR_PROTOCOL_H

/* The interfaces' names and versions. */
#define KL_APP_INDICATOR_MANAGER_NAME			"kl_app_indicator_manager_v1"
#define KL_APP_INDICATOR_MANAGER_VERSION		1
#define KL_APP_INDICATOR_NAME				"kl_app_indicator_v1"

/* kl_app_indicator_manager_v1's requests and errors. */
#define KL_APP_INDICATOR_WIRE_MANAGER_DESTROY		0U
#define KL_APP_INDICATOR_WIRE_MANAGER_CREATE		1U
#define KL_APP_INDICATOR_WIRE_MANAGER_ERROR_INVALID_VALUE	0U
#define KL_APP_INDICATOR_WIRE_MANAGER_ERROR_TOO_MANY	1U

/* kl_app_indicator_v1's requests. */
#define KL_APP_INDICATOR_WIRE_DESTROY			0U
#define KL_APP_INDICATOR_WIRE_SET_TITLE			1U
#define KL_APP_INDICATOR_WIRE_SET_SHAPE			2U
#define KL_APP_INDICATOR_WIRE_SET_MENU			3U
#define KL_APP_INDICATOR_WIRE_SET_ATTENTION		4U
#define KL_APP_INDICATOR_WIRE_COMMIT			5U

/* Its events. */
#define KL_APP_INDICATOR_WIRE_EVENT_CHOSEN		0U
#define KL_APP_INDICATOR_WIRE_EVENT_MENU_CLOSED		1U
#define KL_APP_INDICATOR_WIRE_EVENT_PRESSED		2U
#define KL_APP_INDICATOR_WIRE_EVENT_REFUSED		3U

/* Its errors, and refused's reason. */
#define KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE	0U
#define KL_APP_INDICATOR_WIRE_ERROR_INVALID_MENU	1U
#define KL_APP_INDICATOR_WIRE_ERROR_INCOMPLETE		2U
#define KL_APP_INDICATOR_WIRE_REASON_FULL		1U

/* The limits, the same as the public header's. */
#define KL_APP_INDICATOR_WIRE_SHAPE_SIDE		48U
#define KL_APP_INDICATOR_WIRE_SHAPE_BYTES		2304U
#define KL_APP_INDICATOR_WIRE_APP_ID_MAX		63U
#define KL_APP_INDICATOR_WIRE_TITLE_MAX			127U

#endif
