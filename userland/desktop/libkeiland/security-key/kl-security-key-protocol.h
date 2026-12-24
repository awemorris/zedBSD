/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wire of Keiland's security key operations: the opcodes of
 * kl_security_key_manager_v1 and kl_security_key_request_v1, the values
 * their requests and events carry, and the limits a request keeps to.  The
 * compositor serves them and libkeiland speaks them; both include this
 * header and neither the other's code.
 *
 * kl_security_key_manager_v1 (a global, version 1; shown to the clients of
 * the compositor's own user)
 *   request 0 destroy                       its requests live on
 *   request 1 create_request(new_id kl_security_key_request_v1,
 *                            wl_surface surface, uint operation)
 *                                           a request for a toplevel window
 *   event   0 capabilities(uint flags)      on bind and whenever it changes
 *   error   0 invalid_operation             1 too_many (of a client's requests)
 *
 * kl_security_key_request_v1 (one operation; after done or failed only
 * destroy is valid)
 *   request 0 destroy                       cancels the operation if it runs
 *   request 1 set_relying_party(string id, string name or null)
 *   request 2 set_client_data(array json)
 *   request 3 set_appid(string appid)
 *   request 4 set_user(array id, string name, string display_name)
 *   request 5 set_options(uint user_verification, uint resident_key,
 *                         uint attachment, uint attestation)
 *   request 6 set_timeout(uint milliseconds)
 *   request 7 add_algorithm(int algorithm)
 *   request 8 add_credential(array id, uint transports)
 *   request 9 start
 *   event   0 asking                        the dialog shows
 *   event   1 credential(array id, uint transports, uint attachment,
 *                        int resident_key, uint appid_used)
 *   event   2 authenticator_data(array data)
 *   event   3 assertion(array signature, array user_handle)
 *   event   4 attestation(string format, array statement)
 *   event   5 done                          the events before it are the whole answer
 *   event   6 failed(uint reason)
 *   error   0 started                       a set, add or start after start
 *           1 invalid_value                 an enum out of range
 *           2 too_large                     a limit was passed
 */

#ifndef KEILAND_KL_SECURITY_KEY_PROTOCOL_H
#define KEILAND_KL_SECURITY_KEY_PROTOCOL_H

/* The interfaces' names and versions. */
#define KL_SECURITY_KEY_MANAGER_NAME			"kl_security_key_manager_v1"
#define KL_SECURITY_KEY_MANAGER_VERSION			1U
#define KL_SECURITY_KEY_REQUEST_NAME			"kl_security_key_request_v1"

/* kl_security_key_manager_v1's requests, events and errors. */
#define KL_SECURITY_KEY_WIRE_MANAGER_DESTROY		0U
#define KL_SECURITY_KEY_WIRE_MANAGER_CREATE_REQUEST	1U
#define KL_SECURITY_KEY_WIRE_MANAGER_EVENT_CAPABILITIES	0U
#define KL_SECURITY_KEY_WIRE_MANAGER_ERROR_OPERATION	0U
#define KL_SECURITY_KEY_WIRE_MANAGER_ERROR_TOO_MANY	1U

/* The capabilities' bits. */
#define KL_SECURITY_KEY_WIRE_CAPABILITY_USB		1U

/* What a request is for. */
#define KL_SECURITY_KEY_WIRE_OPERATION_GET		1U
#define KL_SECURITY_KEY_WIRE_OPERATION_CREATE		2U

/* kl_security_key_request_v1's requests. */
#define KL_SECURITY_KEY_WIRE_DESTROY			0U
#define KL_SECURITY_KEY_WIRE_SET_RELYING_PARTY		1U
#define KL_SECURITY_KEY_WIRE_SET_CLIENT_DATA		2U
#define KL_SECURITY_KEY_WIRE_SET_APPID			3U
#define KL_SECURITY_KEY_WIRE_SET_USER			4U
#define KL_SECURITY_KEY_WIRE_SET_OPTIONS		5U
#define KL_SECURITY_KEY_WIRE_SET_TIMEOUT		6U
#define KL_SECURITY_KEY_WIRE_ADD_ALGORITHM		7U
#define KL_SECURITY_KEY_WIRE_ADD_CREDENTIAL		8U
#define KL_SECURITY_KEY_WIRE_START			9U

/* kl_security_key_request_v1's events. */
#define KL_SECURITY_KEY_WIRE_EVENT_ASKING		0U
#define KL_SECURITY_KEY_WIRE_EVENT_CREDENTIAL		1U
#define KL_SECURITY_KEY_WIRE_EVENT_AUTHENTICATOR_DATA	2U
#define KL_SECURITY_KEY_WIRE_EVENT_ASSERTION		3U
#define KL_SECURITY_KEY_WIRE_EVENT_ATTESTATION		4U
#define KL_SECURITY_KEY_WIRE_EVENT_DONE			5U
#define KL_SECURITY_KEY_WIRE_EVENT_FAILED		6U

/* Its errors. */
#define KL_SECURITY_KEY_WIRE_ERROR_STARTED		0U
#define KL_SECURITY_KEY_WIRE_ERROR_INVALID_VALUE	1U
#define KL_SECURITY_KEY_WIRE_ERROR_TOO_LARGE		2U

/* user_verification and resident_key. */
#define KL_SECURITY_KEY_WIRE_DISCOURAGED		0U
#define KL_SECURITY_KEY_WIRE_PREFERRED			1U
#define KL_SECURITY_KEY_WIRE_REQUIRED			2U

/* attachment. */
#define KL_SECURITY_KEY_WIRE_ATTACHMENT_ANY		0U
#define KL_SECURITY_KEY_WIRE_ATTACHMENT_PLATFORM	1U
#define KL_SECURITY_KEY_WIRE_ATTACHMENT_CROSS_PLATFORM	2U

/* attestation; enterprise is treated as indirect. */
#define KL_SECURITY_KEY_WIRE_ATTESTATION_NONE		0U
#define KL_SECURITY_KEY_WIRE_ATTESTATION_INDIRECT	1U
#define KL_SECURITY_KEY_WIRE_ATTESTATION_DIRECT		2U
#define KL_SECURITY_KEY_WIRE_ATTESTATION_ENTERPRISE	3U

/* A credential's transports (bits). */
#define KL_SECURITY_KEY_WIRE_TRANSPORT_USB		1U
#define KL_SECURITY_KEY_WIRE_TRANSPORT_NFC		2U
#define KL_SECURITY_KEY_WIRE_TRANSPORT_BLE		4U
#define KL_SECURITY_KEY_WIRE_TRANSPORT_HYBRID		8U
#define KL_SECURITY_KEY_WIRE_TRANSPORT_INTERNAL		16U

/* failed's reasons. */
#define KL_SECURITY_KEY_WIRE_NOT_ALLOWED		1U
#define KL_SECURITY_KEY_WIRE_EXCLUDED			2U
#define KL_SECURITY_KEY_WIRE_BUSY			3U
#define KL_SECURITY_KEY_WIRE_INVALID			4U
#define KL_SECURITY_KEY_WIRE_FAILED			5U

/*
 * The limits of a request, in bytes without a string's NUL.  A client that
 * passes one hears the too_large error; a fifth request of a client hears
 * too_many.
 */
#define KL_SECURITY_KEY_WIRE_RP_ID_MAX			253U
#define KL_SECURITY_KEY_WIRE_RP_NAME_MAX		256U
#define KL_SECURITY_KEY_WIRE_CLIENT_DATA_MAX		32768U
#define KL_SECURITY_KEY_WIRE_APPID_MAX			1024U
#define KL_SECURITY_KEY_WIRE_USER_ID_MAX		64U
#define KL_SECURITY_KEY_WIRE_USER_NAME_MAX		256U
#define KL_SECURITY_KEY_WIRE_ALGORITHMS_MAX		32U
#define KL_SECURITY_KEY_WIRE_CREDENTIALS_MAX		256U
#define KL_SECURITY_KEY_WIRE_CREDENTIAL_ID_MAX		1023U
#define KL_SECURITY_KEY_WIRE_TIMEOUT_MIN_MS		10000U
#define KL_SECURITY_KEY_WIRE_TIMEOUT_MAX_MS		600000U
#define KL_SECURITY_KEY_WIRE_TIMEOUT_DEFAULT_MS		300000U
#define KL_SECURITY_KEY_WIRE_REQUESTS_MAX		4U

#endif
