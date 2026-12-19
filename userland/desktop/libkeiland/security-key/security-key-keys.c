/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys of an operation: the plugged-in keys found again and again while
 * the operation waits (the nodes have no event a program can wait on), each
 * opened and asked what it is, whether it can do what the request asks, and
 * whether it holds a credential of the relying party (the questions that
 * need no touch).
 */

#include "security-key-private.h"

#include <errno.h>
#include <string.h>

/* What a silent question to a key answered. */
#define SK_PROBE_FOUND	1
#define SK_PROBE_NONE	0
#define SK_PROBE_FAILED	(-1)

static struct sk_key *sk_key_find(struct kl_security_key *operation, const char *path);
static void sk_key_open(struct kl_security_key *operation, const struct pk_os_device *device);
static void sk_key_close(struct sk_key *key);
static unsigned sk_key_eligible(const struct kl_security_key *operation, const struct sk_key *key);
static int sk_key_probe(struct kl_security_key *operation, struct sk_key *key);
static int sk_key_probe_list(struct kl_security_key *operation, struct sk_key *key, int use_appid, int maybe_found, int *found, size_t *first, size_t *count);
static int sk_key_probe_ctap2(struct kl_security_key *operation, struct sk_key *key, const char *rp_id, size_t first, size_t count, int maybe_found);
static int sk_key_probe_u2f(struct kl_security_key *operation, struct sk_key *key, const uint8_t *application, size_t index);
static int sk_algorithms_have_es256(const struct kl_security_key *operation);

/*
 * Counts the keys plugged in (the ones that left and are still held by a job are not).
 */
unsigned
sk_keys_present(
	const struct kl_security_key *operation)
{
	unsigned present;
	size_t index;

	/* The slots that hold a key that is still there. */
	present = 0U;
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		if (operation->keys[index].used && !operation->keys[index].gone)
			present++;
	}

	/* Succeeded: the count. */
	return present;
}

/*
 * Lists the keys again: tells of those that left and those that came, and opens the new ones.
 */
void
sk_scan(
	struct kl_security_key *operation)
{
	struct pk_os_device devices[PK_OS_DEVICES_MAX];
	struct sk_key *key;
	size_t count;
	size_t index;
	size_t listed;
	int compared;
	int error;

	/* The nodes that are keys now; a listing that failed leaves what is known as it is. */
	count = 0U;
	error = pk_os_list(devices, PK_OS_DEVICES_MAX, &count);
	if (error != 0)
		return;

	/* Each key held: gone when its node is not among them. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (!key->used || key->gone)
			continue;
		for (listed = 0U;
		     listed < count;
		     listed++) {
			compared = strcmp(devices[listed].path, key->path);
			if (compared == 0)
				break;
		}
		if (listed < count)
			continue;

		/* The key left: nothing is asked of it again, and the caller is told. */
		key->gone = 1;
		operation->idle = SK_IDLE_NONE;
		sk_event_push(operation, KL_SECURITY_KEY_EVENT_KEY_REMOVED, sk_keys_present(operation), 0U, 0, 0U);
	}

	/* The nodes of keys that left and that no job uses are closed. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (key->used && key->gone && !key->busy)
			sk_key_close(key);
	}

	/* Each node not held yet is opened. */
	for (listed = 0U;
	     listed < count;
	     listed++) {
		key = sk_key_find(operation, devices[listed].path);
		if (key != NULL)
			continue;
		sk_key_open(operation, &devices[listed]);
	}
}

/*
 * Closes every key's node (no job runs any more).
 */
void
sk_keys_close(
	struct kl_security_key *operation)
{
	size_t index;

	/* Each slot that holds a node. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		if (operation->keys[index].used)
			sk_key_close(&operation->keys[index]);
	}
}

/*
 * Finds the keys that can be asked for the operation: probes the keys not
 * probed yet, and tells what to do when none can (end with *fatal, or wait).
 */
int
sk_prepare(
	struct kl_security_key *operation,
	struct sk_key **candidates,
	size_t *candidate_count,
	unsigned *fatal)
{
	struct sk_key *key;
	unsigned first_ineligible;
	size_t present;
	size_t bad;
	size_t ineligible;
	size_t excluded;
	size_t index;
	int error;

	/* Each key not asked yet: whether it can do the request, and whether it holds a credential. */
	*candidate_count = 0U;
	*fatal = 0U;
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (!key->used || key->gone || key->bad || key->probed)
			continue;
		key->ineligible = sk_key_eligible(operation, key);
		if (key->ineligible == 0U) {
			error = sk_key_probe(operation, key);
			if (error != 0) {
				/* The key did not answer: it is asked again at the next round, and left alone after a few. */
				key->failures++;
				if (key->failures >= SK_FAILURES_MAX)
					key->bad = 1;
				continue;
			}
		}
		key->probed = 1;
	}

	/* The keys the operation can go on with, and the reasons the others cannot. */
	present = 0U;
	bad = 0U;
	ineligible = 0U;
	excluded = 0U;
	first_ineligible = 0U;
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		key = &operation->keys[index];
		if (!key->used || key->gone)
			continue;
		present++;
		if (key->bad) {
			bad++;
			continue;
		}
		if (!key->probed)
			continue;
		if (key->ineligible != 0U) {
			ineligible++;
			if (first_ineligible == 0U)
				first_ineligible = key->ineligible;
			continue;
		}
		if (operation->operation == KL_SECURITY_KEY_CREATE && key->excluded) {
			excluded++;
			continue;
		}
		if (operation->operation == KL_SECURITY_KEY_GET && (!key->has_credential || key->no_credential))
			continue;
		candidates[*candidate_count] = key;
		(*candidate_count)++;
	}

	/* A key that holds a credential the page excluded ends a registration, which nothing else can go on with. */
	if (*candidate_count == 0U && excluded != 0U) {
		*fatal = KL_SECURITY_KEY_ERROR_EXCLUDED;
		return 0;
	}

	/* Every key there is cannot do the request: the first one's reason. */
	if (*candidate_count == 0U && ineligible != 0U && ineligible + bad == present) {
		*fatal = first_ineligible;
		return 0;
	}

	/* Every key there is does not answer. */
	if (*candidate_count == 0U && present != 0U && bad == present) {
		*fatal = KL_SECURITY_KEY_ERROR_IO;
		return 0;
	}

	/* Succeeded: the keys to go on with, or none and the operation waits. */
	return 0;
}

/* Finds the slot of the key on a node, held or gone, or NULL. */
static struct sk_key *
sk_key_find(
	struct kl_security_key *operation,
	const char *path)
{
	size_t index;
	int compared;

	/* Each slot with a node. */
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		if (!operation->keys[index].used)
			continue;
		compared = strcmp(operation->keys[index].path, path);
		if (compared == 0)
			return &operation->keys[index];
	}

	/* Succeeded: none holds it. */
	return NULL;
}

/* Opens a node as a key, asks what it is, and tells the caller it came. */
static void
sk_key_open(
	struct kl_security_key *operation,
	const struct pk_os_device *device)
{
	struct pk_transport transport;
	struct pk_hid_io io;
	struct sk_key *key;
	size_t index;
	int error;

	/* A free slot. */
	key = NULL;
	for (index = 0U;
	     index < SK_KEYS_MAX;
	     index++) {
		if (!operation->keys[index].used) {
			key = &operation->keys[index];
			break;
		}
	}
	if (key == NULL)
		return;

	/* The node, taken for this operation alone where the system can; a node somebody else holds is tried again at the next round. */
	memset(key, 0, sizeof(*key));
	key->handle.descriptor = -1;
	error = pk_os_open(&key->handle, device->path, 1, &io);
	if (error != 0)
		return;
	key->used = 1;
	memcpy(key->path, device->path, sizeof(key->path));
	operation->idle = SK_IDLE_NONE;

	/* The channel; a key that does not give one is held, and left alone. */
	error = pk_hid_open(&key->hid, &io, SK_INIT_MS);
	if (error != 0) {
		key->bad = 1;
		sk_event_push(operation, KL_SECURITY_KEY_EVENT_KEY_INSERTED, sk_keys_present(operation), 0U, 0, 0U);
		return;
	}

	/* The CTAP2 commands over the channel. */
	pk_hid_transport(&transport, &key->hid);
	pk_device_init(&key->device, &transport, SK_PROBE_MS);

	/* What the key speaks: CTAP2 when its INIT says so (then it tells what it is), U2F when it takes CTAPHID_MSG. */
	if ((key->hid.capabilities & PK_HID_CAPABILITY_CBOR) != 0U) {
		key->ctap2 = 1;
		error = pk_ctap2_get_info(&key->device, &key->info);
		if (error != 0)
			key->bad = 1;
	}
	if ((key->hid.capabilities & PK_HID_CAPABILITY_NMSG) == 0U) {
		if (!key->ctap2 || (key->info.versions & PK_INFO_U2F_V2) != 0U)
			key->u2f = 1;
	}
	if (!key->ctap2 && !key->u2f)
		key->bad = 1;

	/* The caller is told the key came. */
	sk_event_push(operation, KL_SECURITY_KEY_EVENT_KEY_INSERTED, sk_keys_present(operation), 0U, 0, 0U);
}

/* Closes a key's node and frees its slot. */
static void
sk_key_close(
	struct sk_key *key)
{
	/* The node, and with it the grab. */
	pk_os_close(&key->handle);
	memset(key, 0, sizeof(*key));
}

/* Tells why a key cannot do the request: 0 when it can, else the error the operation ends with when no key can. */
static unsigned
sk_key_eligible(
	const struct kl_security_key *operation,
	const struct sk_key *key)
{
	int pin_set;
	int builtin;
	int resident;
	int es256;

	/* What the key can verify the user with. */
	pin_set = 0;
	builtin = 0;
	if (key->ctap2) {
		if ((key->info.options & PK_OPTION_CLIENT_PIN_SET) != 0U)
			pin_set = 1;
		if ((key->info.options & PK_OPTION_UV) != 0U)
			builtin = 1;
	}

	/* A registration of a platform authenticator cannot be made on a key on USB. */
	if (operation->operation == KL_SECURITY_KEY_CREATE && operation->attachment == KL_SECURITY_KEY_ATTACHMENT_PLATFORM)
		return KL_SECURITY_KEY_ERROR_NO_AUTHENTICATOR;

	/* A key of U2F has no user verification, and cannot keep a credential of its own. */
	if (!key->ctap2) {
		if (operation->user_verification == KL_SECURITY_KEY_REQUIRED)
			return KL_SECURITY_KEY_ERROR_NO_VERIFICATION;
		if (operation->operation == KL_SECURITY_KEY_CREATE) {
			resident = 0;
			if (operation->resident_key == KL_SECURITY_KEY_REQUIRED)
				resident = 1;
			if (operation->resident_key_option == KL_SECURITY_KEY_OPTION_TRUE)
				resident = 1;
			if (resident)
				return KL_SECURITY_KEY_ERROR_RESIDENT_KEY;
			es256 = sk_algorithms_have_es256(operation);
			if (!es256)
				return KL_SECURITY_KEY_ERROR_ALGORITHM;
		}

		/* Succeeded: U2F does it. */
		return 0U;
	}

	/* A key of CTAP2: a resident key when required, and a way to verify the user when required. */
	if (operation->operation == KL_SECURITY_KEY_CREATE) {
		resident = 0;
		if (operation->resident_key == KL_SECURITY_KEY_REQUIRED)
			resident = 1;
		if (operation->resident_key_option == KL_SECURITY_KEY_OPTION_TRUE)
			resident = 1;
		if (resident && (key->info.options & PK_OPTION_RK) == 0U)
			return KL_SECURITY_KEY_ERROR_RESIDENT_KEY;
	}
	if (operation->user_verification == KL_SECURITY_KEY_REQUIRED && !pin_set && !builtin)
		return KL_SECURITY_KEY_ERROR_NO_VERIFICATION;

	/* Succeeded: CTAP2 does it. */
	return 0U;
}

/* Asks a key, without a touch, whether it holds a credential of the request's list (get) or one the page excluded (create). */
static int
sk_key_probe(
	struct kl_security_key *operation,
	struct sk_key *key)
{
	size_t first;
	size_t count;
	int found;
	int error;

	/* A registration: the list is the excluded credentials. */
	if (operation->operation == KL_SECURITY_KEY_CREATE) {
		key->excluded = 0;
		if (operation->credential_count == 0U)
			return 0;
		error = sk_key_probe_list(operation, key, 0, 0, &found, &first, &count);
		if (error != 0)
			return error;
		if (found)
			key->excluded = 1;

		/* Succeeded: known. */
		return 0;
	}

	/* A sign-in without a list: a key of CTAP2 may hold any credential of the relying party, a key of U2F none. */
	if (operation->credential_count == 0U) {
		if (key->ctap2)
			key->has_credential = 1;
		else
			key->no_credential = 1;
		return 0;
	}

	/* A sign-in with a list: the relying party's ID first, then the appid for the old credentials. */
	error = sk_key_probe_list(operation, key, 0, 1, &found, &first, &count);
	if (error != 0)
		return error;
	if (!found && operation->appid != NULL) {
		error = sk_key_probe_list(operation, key, 1, 1, &found, &first, &count);
		if (error != 0)
			return error;
		if (found)
			key->use_appid = 1;
	}
	key->has_credential = found;
	key->match_first = first;
	key->match_count = count;

	/* Succeeded: known. */
	return 0;
}

/* Asks a key the same silent question about the list, a batch at a time: *found, and the batch that holds one. */
static int
sk_key_probe_list(
	struct kl_security_key *operation,
	struct sk_key *key,
	int use_appid,
	int maybe_found,
	int *found,
	size_t *first,
	size_t *count)
{
	const uint8_t *application;
	const char *rp_id;
	size_t batch;
	size_t start;
	size_t take;
	int answer;

	/* Who is asked for: the relying party's ID, or the appid. */
	rp_id = operation->rp_id;
	application = operation->rp_hash;
	if (use_appid) {
		rp_id = operation->appid;
		application = operation->appid_hash;
	}

	/* How many credentials a question may name: the key's limit, or one (a key of U2F takes one handle). */
	batch = 1U;
	if (key->ctap2 && key->info.max_credential_count > 1U)
		batch = key->info.max_credential_count;

	/* Each batch of the list, until the key says it holds one. */
	*found = 0;
	*first = 0U;
	*count = 0U;
	for (start = 0U;
	     start < operation->credential_count;
	     start += batch) {
		take = operation->credential_count - start;
		if (take > batch)
			take = batch;
		if (key->ctap2)
			answer = sk_key_probe_ctap2(operation, key, rp_id, start, take, maybe_found);
		else
			answer = sk_key_probe_u2f(operation, key, application, start);
		if (answer == SK_PROBE_FAILED)
			return EIO;
		if (answer == SK_PROBE_FOUND) {
			*found = 1;
			*first = start;
			*count = take;
			break;
		}
	}

	/* Succeeded: the key answered each question. */
	return 0;
}

/* Asks a key of CTAP2 for an assertion without presence, naming a batch of the list. */
static int
sk_key_probe_ctap2(
	struct kl_security_key *operation,
	struct sk_key *key,
	const char *rp_id,
	size_t first,
	size_t count,
	int maybe_found)
{
	struct pk_assertion_request request;
	struct pk_assertion_reply reply;
	int error;

	/* The question: the relying party, the batch, and no presence (the key tells without a touch whether it knows one). */
	memset(&request, 0, sizeof(request));
	request.rp_id = rp_id;
	request.presence = 0;
	memcpy(request.client_data_hash, operation->client_data_hash, sizeof(request.client_data_hash));
	request.allow_ids = &operation->credential_ids[first];
	request.allow_sizes = &operation->credential_sizes[first];
	request.allow_count = count;
	key->device.keepalive = NULL;
	key->device.keepalive_context = NULL;
	key->device.timeout_ms = SK_PROBE_MS;
	error = pk_ctap2_get_assertion(&key->device, &request, &reply);
	pk_crypto_wipe(&reply, sizeof(reply));

	/* The key holds one. */
	if (error == 0)
		return SK_PROBE_FOUND;

	/* The key holds none. */
	if (error == EPROTO && key->device.last_status == PK_CTAP2_NO_CREDENTIALS)
		return SK_PROBE_NONE;

	/* Another refusal (a key that wants user verification even for this): not known, and the touch will tell. */
	if (error == EPROTO) {
		if (maybe_found)
			return SK_PROBE_FOUND;
		return SK_PROBE_NONE;
	}

	/* Succeeded: the key did not answer. */
	return SK_PROBE_FAILED;
}

/* Asks a key of U2F whether a key handle is its own, without a touch. */
static int
sk_key_probe_u2f(
	struct kl_security_key *operation,
	struct sk_key *key,
	const uint8_t *application,
	size_t index)
{
	struct pk_u2f_authentication authentication;
	struct pk_u2f_wait wait;
	int error;

	/* A key handle of U2F is at most 255 bytes. */
	if (operation->credential_sizes[index] > PK_U2F_KEY_HANDLE_MAX)
		return SK_PROBE_NONE;

	/* The check-only question, which the key answers at once. */
	memset(&wait, 0, sizeof(wait));
	wait.timeout_ms = SK_PROBE_MS;
	memset(&authentication, 0, sizeof(authentication));
	error = pk_u2f_authenticate(&key->hid, PK_U2F_CHECK_ONLY, operation->client_data_hash, application,
				    operation->credential_ids[index], operation->credential_sizes[index], &wait,
				    &authentication);

	/* The key knows the handle: it asks for the touch it would need. */
	if (error == 0)
		return SK_PROBE_FOUND;

	/* The key does not know it. */
	if (error == EPROTO)
		return SK_PROBE_NONE;

	/* Succeeded: the key did not answer. */
	return SK_PROBE_FAILED;
}

/* Tells whether the page's algorithms include ES256, the one algorithm of U2F. */
static int
sk_algorithms_have_es256(
	const struct kl_security_key *operation)
{
	size_t index;

	/* Each algorithm. */
	for (index = 0U;
	     index < operation->algorithm_count;
	     index++) {
		if (operation->algorithms[index] == PK_COSE_ES256)
			return 1;
	}

	/* Succeeded: ES256 is not among them. */
	return 0;
}
