/* Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib */
#define _POSIX_C_SOURCE 200809L
#include "userland/base/net/wifi-store.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define WIFI_STORE_ROOT_DIRECTORY "/etc"
#define WIFI_STORE_ROOT_TARGET "wifi.conf"
#define WIFI_STORE_USER_TARGET ".wifi.conf"
#define WIFI_STORE_LOCK_TARGET ".wifi.conf.lock"
#define WIFI_STORE_PASSWD_BUFFER 2048U
#define WIFI_STORE_PASSWD_FILE_MAX 65536U
#define WIFI_STORE_PASSWD_LINE_MAX 1024U
#define WIFI_STORE_TEMP_ATTEMPTS 128U
#define WIFI_STORE_LOCK_TIMEOUT_NS 5000000000ULL
#define WIFI_STORE_LOCK_POLL_NS 10000000L

#ifdef WIFI_STORE_TESTING
static unsigned char wifi_store_failure_pending[WIFI_STORE_TEST_UNLOCK + 1U];
static int wifi_store_failure_errno[WIFI_STORE_TEST_UNLOCK + 1U];
static wifi_store_test_load_after_read_hook_t
	wifi_store_load_after_read_hook;

void
wifi_store_test_fail_once(enum wifi_store_test_stage stage, int error)
{
	/* Handles the stage condition. */
	if (stage > WIFI_STORE_TEST_NONE && stage <= WIFI_STORE_TEST_UNLOCK) {
		wifi_store_failure_pending[stage] = 1U;
		wifi_store_failure_errno[stage] = error;
	}
}

void
wifi_store_test_set_load_after_read_hook(
	wifi_store_test_load_after_read_hook_t hook)
{
	wifi_store_load_after_read_hook = hook;
}

static int
test_load_after_read(int directory, const char *target)
{
	wifi_store_test_load_after_read_hook_t hook;

	hook = wifi_store_load_after_read_hook;
	wifi_store_load_after_read_hook = NULL;

	/* Returns the computed result. */
	return hook != NULL ? hook(directory, target) : 0;
}

static int
test_failure(enum wifi_store_test_stage stage)
{
	/* Handles an operation failure. */
	if (stage <= WIFI_STORE_TEST_NONE || stage > WIFI_STORE_TEST_UNLOCK ||
	    wifi_store_failure_pending[stage] == 0)

		/* Reports successful completion. */
		return 0;
	wifi_store_failure_pending[stage] = 0;
	errno = wifi_store_failure_errno[stage] != 0 ?
	    wifi_store_failure_errno[stage] : EIO;

	/* Reports operation failure. */
	return -1;
}
#define WIFI_STORE_FAIL(stage) test_failure(stage)
#define WIFI_STORE_LOAD_AFTER_READ(directory, target) \
	test_load_after_read((directory), (target))
#else
#define WIFI_STORE_FAIL(stage) 0
#define WIFI_STORE_LOAD_AFTER_READ(directory, target) 0
#endif

struct selected_store {
	int directory;
	uid_t uid;
	gid_t gid;
	const char *target;
};

int wifi_store_update_at(int directory, const char *target, uid_t uid, gid_t gid, const struct wifi_store_edit *edit, char *error, size_t error_capacity);
static int apply_edit(struct wifi_conf_model *model, const struct wifi_store_edit *edit, char *error, size_t error_capacity);

static int
copy_diagnostic(char *error, size_t capacity, const char *message)
{
	static const char marker[] = "[truncated]";
	size_t length, prefix;

	/* Handles an operation failure. */
	if (error == NULL || capacity == 0)
		return 0;
	length = strlen(message);

	/* Checks the current data length. */
	if (length < capacity) {
		memcpy(error, message, length + 1U);

		/* Reports successful completion. */
		return 0;
	}

	/* Handles the capacity condition. */
	if (capacity > sizeof(marker)) {
		prefix = capacity - sizeof(marker);
		memcpy(error, message, prefix);
		memcpy(error + prefix, marker, sizeof(marker));
	} else {
		/* A buffer this small cannot hold the complete marker. */
		memcpy(error, marker, capacity - 1U);
		error[capacity - 1U] = '\0';
	}

	/* Reports successful completion. */
	return 0;
}

static int
store_error(char *error, size_t capacity, int number, const char *stage,
	    int durability_uncertain)
{
	char message[WIFI_CONF_DIAGNOSTIC_MAX];

	/* Handles the durability uncertain condition. */
	if (durability_uncertain) {
		(void)snprintf(message, sizeof(message),
		    "wifi.conf: %s failed after publication; durability is uncertain: %s",
		    stage, strerror(number));
	} else {
		(void)snprintf(message, sizeof(message), "wifi.conf: %s: %s",
		    stage, strerror(number));
	}
	(void)copy_diagnostic(error, capacity, message);
	wifi_conf_explicit_clear(message, sizeof(message));
	errno = number;

	/* Reports operation failure. */
	return -1;
}

static int
store_cleanup_error(char *error, size_t capacity, int original_error,
		    int cleanup_error, int sanitized)
{
	char message[WIFI_CONF_DIAGNOSTIC_MAX];

	(void)snprintf(message, sizeof(message),
	    "wifi.conf: update failed: %s; cleanup failed (%s); %s temporary remains",
	    strerror(original_error), strerror(cleanup_error),
	    sanitized ? "sanitized" : "credential-bearing");
	(void)copy_diagnostic(error, capacity, message);
	wifi_conf_explicit_clear(message, sizeof(message));
	errno = original_error;

	/* Reports operation failure. */
	return -1;
}

static int
status_regular(const struct stat *status, uid_t uid, gid_t gid)
{
	/* Handles a failed S ISREG operation. */
	if (!S_ISREG(status->st_mode) || status->st_nlink != 1 ||
	    status->st_uid != uid || status->st_gid != gid ||
	    (status->st_mode & 07777U) != 0600U) {
		errno = EPERM;

		/* Reports operation failure. */
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

static int
descriptor_regular(int descriptor, uid_t uid, gid_t gid,
		   struct stat *result)
{
	struct stat status;

	/* Handles a failed fstat operation. */
	if (fstat(descriptor, &status) != 0)
		return -1;

	/* Handles a failed status regular operation. */
	if (status_regular(&status, uid, gid) != 0)
		return -1;

	/* Handles the result availability. */
	if (result != NULL)
		*result = status;
	/* Reports successful completion. */
	return 0;
}

static int
same_inode(const struct stat *left, const struct stat *right)
{
	/* Returns the computed result. */
	return left->st_dev == right->st_dev && left->st_ino == right->st_ino;
}

static int
named_inode_matches(int directory, const char *name,
		    const struct stat *expected, uid_t uid, gid_t gid)
{
	struct stat status;

	/* Handles a failed fstatat operation. */
	if (fstatat(directory, name, &status, AT_SYMLINK_NOFOLLOW) != 0)
		return -1;

	/* Handles a failed status regular operation. */
	if (status_regular(&status, uid, gid) != 0)
		return -1;

	/* Handles a failed same inode operation. */
	if (!same_inode(&status, expected)) {
		errno = EBUSY;

		/* Reports operation failure. */
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

static int
descriptor_store_directory(int descriptor, uid_t uid,
			   struct stat *result)
{
	struct stat status;

	/* Handles a failed fstat operation. */
	if (fstat(descriptor, &status) != 0)
		return -1;

	/* Handles a failed S ISDIR operation. */
	if (!S_ISDIR(status.st_mode)) {
		errno = ENOTDIR;

		/* Reports operation failure. */
		return -1;
	}

	/* Checks the operation status. */
	if (status.st_uid != uid || (status.st_mode & 0022U) != 0) {
		errno = EPERM;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the result availability. */
	if (result != NULL)
		*result = status;
	/* Reports successful completion. */
	return 0;
}

static uint64_t
timespec_nanoseconds(const struct timespec *value)
{
	/* Returns the computed result. */
	return (uint64_t)value->tv_sec * 1000000000ULL +
	       (uint64_t)value->tv_nsec;
}

static int
acquire_record_lock(int descriptor, short type)
{
	uint64_t remaining;
	struct flock lock;
	struct timespec now, delay;
	uint64_t deadline;
	int first_attempt = 1;

	/* Handles a failed clock gettime operation. */
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return -1;
	deadline = timespec_nanoseconds(&now) + WIFI_STORE_LOCK_TIMEOUT_NS;
	memset(&lock, 0, sizeof(lock));
	lock.l_type = type;
	lock.l_whence = SEEK_SET;
	delay.tv_sec = 0;
	delay.tv_nsec = WIFI_STORE_LOCK_POLL_NS;
	for (;;) {
		/* The initial attempt is immediate; every retry is deadline-gated. */
		if (!first_attempt) {
			/* Handles a failed clock gettime operation. */
			if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
				return -1;

			/* Handles a failed timespec nanoseconds operation. */
			if (timespec_nanoseconds(&now) >= deadline) {
				errno = ETIMEDOUT;

				/* Reports operation failure. */
				return -1;
			}
		}
		first_attempt = 0;

		/* Handles a failed fcntl operation. */
		if (fcntl(descriptor, F_SETLK, &lock) == 0)
			return 0;

		/* Handles the reported system error. */
		if (errno != EACCES && errno != EAGAIN)
			return -1;

		/* Handles a failed clock gettime operation. */
		if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
			return -1;

		/* Handles a failed timespec nanoseconds operation. */
		if (timespec_nanoseconds(&now) >= deadline) {
			errno = ETIMEDOUT;

			/* Reports operation failure. */
			return -1;
		}
		remaining = deadline - timespec_nanoseconds(&now);

		delay.tv_sec = 0;
		delay.tv_nsec = remaining < (uint64_t)WIFI_STORE_LOCK_POLL_NS
		    ? (long)remaining : WIFI_STORE_LOCK_POLL_NS;

		/* Handles a failed nanosleep operation. */
		if (nanosleep(&delay, NULL) != 0)
			return -1;
	}
}

static int
release_record_lock(int descriptor)
{
	int function_result;
	struct flock lock;

	memset(&lock, 0, sizeof(lock));
	lock.l_type = F_UNLCK;
	lock.l_whence = SEEK_SET;

	/* Obtains the fcntl result. */
	function_result = fcntl(descriptor, F_SETLK, &lock);

	/* Returns the computed result. */
	return function_result;
}

static int
open_lock(int directory, uid_t uid, gid_t gid, short type)
{
	struct stat descriptor_status;
	int descriptor, created = 0, saved;

	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(WIFI_STORE_TEST_LOCK_OPEN) != 0)
		return -1;
	descriptor = openat(directory, WIFI_STORE_LOCK_TARGET,
	    O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);

	/* Checks the file descriptor. */
	if (descriptor >= 0)
		created = 1;
	else if (errno == EEXIST) {
		descriptor = openat(directory, WIFI_STORE_LOCK_TARGET,
		    O_RDWR | O_NOFOLLOW | O_CLOEXEC);
	}

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return -1;

	/* Handles a failed fchmod operation. */
	if (created && (fchmod(descriptor, 0600) != 0 ||
	    fchown(descriptor, uid, gid) != 0)) {
		saved = errno;
		(void)close(descriptor);
		errno = saved;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed descriptor regular operation. */
	if (descriptor_regular(descriptor, uid, gid, NULL) != 0) {
		saved = errno;
		(void)close(descriptor);
		errno = saved;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(WIFI_STORE_TEST_LOCK_ACQUIRE) != 0 ||
	    acquire_record_lock(descriptor, type) != 0) {
		saved = errno;
		(void)close(descriptor);
		errno = saved;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles a failed descriptor regular operation. */
	if (descriptor_regular(descriptor, uid, gid, &descriptor_status) != 0 ||
	    named_inode_matches(directory, WIFI_STORE_LOCK_TARGET,
	    &descriptor_status, uid, gid) != 0) {
		saved = errno;
		(void)release_record_lock(descriptor);
		(void)close(descriptor);
		errno = saved;

		/* Reports operation failure. */
		return -1;
	}

	/* Returns the computed result. */
	return descriptor;
}

static int
read_checked_file(int directory, const char *name, uid_t uid, gid_t gid,
		  unsigned char **result, size_t *result_length,
		  struct stat *result_status,
		  enum wifi_store_test_stage open_stage,
		  enum wifi_store_test_stage read_stage)
{
	struct stat status;
	unsigned char *buffer = NULL;
	size_t offset = 0, capacity;
	int descriptor = -1, saved;
	ssize_t count;

	(void)open_stage;
	(void)read_stage;
	*result = NULL;
	*result_length = 0;
	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(open_stage) != 0)
		return -1;
	descriptor = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return -1;

	/* Handles a failed descriptor regular operation. */
	if (descriptor_regular(descriptor, uid, gid, &status) != 0)
		goto failed;

	/* Checks the operation status. */
	if (status.st_size < 0 || (uint64_t)status.st_size > WIFI_CONF_FILE_MAX) {
		errno = EFBIG;
		goto failed;
	}
	capacity = (size_t)status.st_size;
	buffer = malloc(capacity + 1U);

	/* Handles the buffer availability. */
	if (buffer == NULL)
		goto failed;

	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(read_stage) != 0)
		goto failed;
	while (offset < capacity) {
		count = read(descriptor, buffer + offset, capacity - offset);

		/* Handles the reported system error. */
		if (count < 0 && errno == EINTR)
			continue;

		/* Checks the remaining item count. */
		if (count <= 0) {
			/* Checks the remaining item count. */
			if (count == 0)
				errno = EIO;
			goto failed;
		}
		offset += (size_t)count;
	}
	count = read(descriptor, buffer + capacity, 1U);

	/* Handles the reported system error. */
	if (count < 0 && errno == EINTR)
		count = read(descriptor, buffer + capacity, 1U);

	/* Checks the remaining item count. */
	if (count != 0) {
		/* Checks the remaining item count. */
		if (count > 0)
			errno = EFBIG;
		goto failed;
	}

	/* Handles a failed close operation. */
	if (close(descriptor) != 0)
		goto failed_closed;
	descriptor = -1;
	*result = buffer;
	*result_length = capacity;
	/* Handles the result status availability. */
	if (result_status != NULL)
		*result_status = status;
	/* Reports successful completion. */
	return 0;

failed:
	saved = errno;
	(void)close(descriptor);
	errno = saved;
failed_closed:
	saved = errno;

	/* Handles the buffer availability. */
	if (buffer != NULL) {
		wifi_conf_explicit_clear(buffer, capacity + 1U);
		free(buffer);
	}
	errno = saved;

	/* Reports operation failure. */
	return -1;
}

static int
write_all(int descriptor, const unsigned char *bytes, size_t length)
{
	ssize_t count;
	size_t offset = 0;

	while (offset < length) {
		count = write(descriptor, bytes + offset, length - offset);

		/* Handles the reported system error. */
		if (count < 0 && errno == EINTR)
			continue;

		/* Checks the remaining item count. */
		if (count <= 0) {
			/* Checks the remaining item count. */
			if (count == 0)
				errno = EIO;

			/* Reports operation failure. */
			return -1;
		}
		offset += (size_t)count;
	}

	/* Reports successful completion. */
	return 0;
}

static int
open_unique_temporary(int directory, uid_t uid, gid_t gid, char *name,
		      size_t capacity, struct stat *result_status)
{
	struct timespec now;
	unsigned attempt;
	int descriptor, saved;
	unsigned long nonce = 0;

	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(WIFI_STORE_TEST_TEMP_CREATE) != 0)
		return -1;

	/* Handles a failed clock gettime operation. */
	if (clock_gettime(CLOCK_MONOTONIC, &now) == 0)
		nonce = (unsigned long)now.tv_nsec;
	for (attempt = 0; attempt < WIFI_STORE_TEMP_ATTEMPTS; attempt++) {
		/* Handles a failed snprintf operation. */
		if (snprintf(name, capacity, ".wifi.conf.tmp.%ld.%lu.%u",
		    (long)getpid(), nonce, attempt) >= (int)capacity) {
			errno = ENAMETOOLONG;

			/* Reports operation failure. */
			return -1;
		}
		descriptor = openat(directory, name,
		    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);

		/* Handles the reported system error. */
		if (descriptor < 0 && errno == EEXIST)
			continue;

		/* Checks the file descriptor. */
		if (descriptor < 0)
			return -1;

		/* Handles a failed fchmod operation. */
		if (fchmod(descriptor, 0600) == 0 &&
		    fchown(descriptor, uid, gid) == 0 &&
		    descriptor_regular(descriptor, uid, gid, result_status) == 0)

			/* Returns the computed result. */
			return descriptor;
		saved = errno;
		(void)close(descriptor);
		(void)unlinkat(directory, name, 0);
		errno = saved;

		/* Reports operation failure. */
		return -1;
	}
	errno = EEXIST;

	/* Reports operation failure. */
	return -1;
}

static int
unlink_temporary(int directory, const char *name,
		 const struct stat *expected, uid_t uid, gid_t gid,
		 int force_failure)
{
	int function_result;

	/* Handles a failed named inode matches operation. */
	if (named_inode_matches(directory, name, expected, uid, gid) != 0)
		return -1;
#ifdef WIFI_STORE_TESTING

	/* Handles an operation failure. */
	if (force_failure) {
		/* Exercise a real failing unlinkat call without deleting the file. */
		/* Obtains the unlinkat result. */
		function_result = unlinkat(directory, name, AT_REMOVEDIR);

		/* Returns the computed result. */
		return function_result;
	}
#else
	(void)force_failure;
#endif

	/* Obtains the unlinkat result. */
	function_result = unlinkat(directory, name, 0);

	/* Returns the computed result. */
	return function_result;
}

static int
sanitize_temporary(int directory, const char *name,
		   const struct stat *expected, uid_t uid, gid_t gid)
{
	struct stat status;
	int descriptor, result = -1, saved;

	descriptor = openat(directory, name,
	    O_WRONLY | O_NOFOLLOW | O_CLOEXEC);

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return -1;

	/* Handles a failed descriptor regular operation. */
	if (descriptor_regular(descriptor, uid, gid, &status) != 0)
		goto done;

	/* Handles a failed same inode operation. */
	if (!same_inode(&status, expected)) {
		errno = EBUSY;
		goto done;
	}

	/* Handles a failed ftruncate operation. */
	if (ftruncate(descriptor, 0) != 0 || fsync(descriptor) != 0)
		goto done;
	result = 0;

done:
	saved = errno;

	/* Handles a failed close operation. */
	if (close(descriptor) != 0 && result == 0) {
		saved = errno;
		result = -1;
	}
	errno = saved;

	/* Returns the computed result. */
	return result;
}

static int
remove_temporary(int directory, const char *name,
		 const struct stat *expected, uid_t uid, gid_t gid,
		 int *sanitized)
{
	unsigned attempt;
	int force_failure = 0, saved;

	*sanitized = 0;
	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(WIFI_STORE_TEST_CLEANUP) != 0)
		force_failure = 1;

	/* Handles the reported system error. */
	if (unlink_temporary(directory, name, expected, uid, gid,
	    force_failure) == 0 || errno == ENOENT)

		/* Reports successful completion. */
		return 0;

	/* Once removal fails, erase and synchronize the credential bytes. */
	if (sanitize_temporary(directory, name, expected, uid, gid) == 0) {
		*sanitized = 1;
	} else {
		saved = errno;
		errno = saved;

		/* Reports operation failure. */
		return -1;
	}
	for (attempt = 0; attempt < 3U; attempt++) {
		/* Handles the reported system error. */
		if (unlink_temporary(directory, name, expected, uid, gid,
		    force_failure) == 0 || errno == ENOENT)

			/* Reports successful completion. */
			return 0;

		/* Handles the reported system error. */
		if (errno == EINTR)
			continue;
	}

	/* Reports operation failure. */
	return -1;
}

static int
finish_lock(int descriptor, int failed, int *saved_errno, char *error,
	    size_t error_capacity)
{
	int function_result;
	int unlock_error = 0, close_error = 0;

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return failed ? -1 : 0;

	/* Handles a failed release record lock operation. */
	if (release_record_lock(descriptor) != 0 ||
	    WIFI_STORE_FAIL(WIFI_STORE_TEST_UNLOCK) != 0)
		unlock_error = errno;

	/* Handles a failed close operation. */
	if (close(descriptor) != 0)
		close_error = errno;

	/* Handles an operation failure. */
	if (!failed && (unlock_error != 0 || close_error != 0)) {
		*saved_errno = unlock_error != 0 ? unlock_error : close_error;
		/* Obtains the store error result. */
		function_result = store_error(error, error_capacity, *saved_errno,
		    unlock_error != 0 ? "unlock" : "close lock", 0);

		/* Returns the computed result. */
		return function_result;
	}

	/* Handles an operation failure. */
	if (failed)
		errno = *saved_errno != 0 ? *saved_errno : EIO;

	/* Returns the computed result. */
	return failed ? -1 : 0;
}

int
wifi_store_load_at(int directory, const char *target, uid_t uid, gid_t gid,
		   struct wifi_conf_model *model, char *error,
		   size_t error_capacity)
{
	int function_result;
	struct wifi_conf_model loaded;
	struct stat target_status;
	unsigned char *input = NULL;
	size_t input_length = 0;
	int lock_descriptor = -1, failed = 0, saved = 0, finish_result;

	wifi_conf_model_init(&loaded);

	/* Handles an operation failure. */
	if (error != NULL && error_capacity != 0)
		error[0] = '\0';

	/* Handles a failed descriptor store directory operation. */
	if (target == NULL || model == NULL ||
	    descriptor_store_directory(directory, uid, NULL) != 0) {
		/* Obtains the store error result. */
		function_result = store_error(error, error_capacity,
		    errno != 0 ? errno : EINVAL, "invalid load request", 0);

		/* Returns the computed result. */
		return function_result;
	}
	lock_descriptor = open_lock(directory, uid, gid, F_RDLCK);

	/* Handles the lock descriptor condition. */
	if (lock_descriptor < 0) {
		/* Obtains the store error result. */
		function_result = store_error(error, error_capacity, errno, "open or lock", 0);

		/* Returns the computed result. */
		return function_result;
	}

	/* Handles a failed read checked file operation. */
	if (read_checked_file(directory, target, uid, gid, &input,
	    &input_length, &target_status, WIFI_STORE_TEST_TARGET_OPEN,
	    WIFI_STORE_TEST_TARGET_READ) != 0) {
		failed = 1;
		saved = errno;
	} else if (WIFI_STORE_FAIL(WIFI_STORE_TEST_PARSE) != 0 ||
	    wifi_conf_parse(input, input_length, &loaded, error,
	    error_capacity) != 0) {
		failed = 1;
		saved = errno;
	} else if (WIFI_STORE_LOAD_AFTER_READ(directory, target) != 0 ||
	    named_inode_matches(directory, target, &target_status, uid,
	    gid) != 0) {
		failed = 1;
		saved = errno != 0 ? errno : EIO;
	}

	/* Handles the input availability. */
	if (input != NULL) {
		wifi_conf_explicit_clear(input, input_length + 1U);
		free(input);
	}

	/* Handles an operation failure. */
	if (failed && (error == NULL || error_capacity == 0 || error[0] == '\0')) {
		(void)store_error(error, error_capacity, saved,
		    "read credential store", 0);
	}
	finish_result = finish_lock(lock_descriptor, failed, &saved, error,
	    error_capacity);

	/* Handles the finish result condition. */
	if (finish_result == 0) {
		wifi_conf_model_clear(model);
		*model = loaded;
		wifi_conf_model_clear(&loaded);

		/* Reports successful completion. */
		return 0;
	}
	wifi_conf_model_clear(&loaded);

	/* Reports operation failure. */
	return -1;
}

int
wifi_store_set_key_at(int directory, const char *target, uid_t uid, gid_t gid,
		      const void *ssid, size_t ssid_length,
		      const void *passphrase, size_t passphrase_length,
		      int automatic, char *error, size_t error_capacity)
{
	char ssid_text[WIFI_CONF_SSID_MAX + 1U];
	char passphrase_text[WIFI_CONF_PASSPHRASE_MAX + 1U];
	struct wifi_store_edit edit;
	int updated;
	int saved;

	/* Checks the counted fields before they become text for the edit. */
	if (wifi_conf_validate_profile(ssid, ssid_length, passphrase,
	    passphrase_length, error, error_capacity) != 0)
		return -1;

	/* Refuses a mode that is neither manual nor automatic. */
	if (automatic != 0 && automatic != 1) {
		errno = EINVAL;
		(void)store_error(error, error_capacity, errno, "invalid update mode", 0);
		return -1;
	}

	/* The edit: add the SSID, or replace its key and mode. */
	memcpy(ssid_text, ssid, ssid_length);
	ssid_text[ssid_length] = '\0';
	memcpy(passphrase_text, passphrase, passphrase_length);
	passphrase_text[passphrase_length] = '\0';
	edit.kind = WIFI_STORE_EDIT_SET;
	edit.ssid = ssid_text;
	edit.passphrase = passphrase_text;
	edit.automatic = automatic;

	/* The locked rewrite; the text copy of the key is wiped either way. */
	updated = wifi_store_update_at(directory, target, uid, gid, &edit,
	    error, error_capacity);
	saved = errno;
	wifi_conf_explicit_clear(passphrase_text, sizeof(passphrase_text));
	errno = saved;
	if (updated != 0)
		return -1;

	/* Succeeded: the store holds the profile. */
	return 0;
}

/* Applies one edit to a parsed store model. */
static int
apply_edit(
	struct wifi_conf_model *model,
	const struct wifi_store_edit *edit,
	char *error,
	size_t error_capacity)
{
	size_t ssid_length;
	size_t passphrase_length;
	int applied;

	/* The counted SSID and key (none for a delete, or for a modify that keeps the key). */
	ssid_length = strnlen(edit->ssid, WIFI_CONF_SSID_MAX + 1U);
	passphrase_length = 0U;
	if (edit->passphrase != NULL)
		passphrase_length = strnlen(edit->passphrase, WIFI_CONF_PASSPHRASE_MAX + 1U);

	/* Each kind of edit is the configuration model's. */
	applied = -1;
	switch (edit->kind) {
	case WIFI_STORE_EDIT_SET:
		applied = wifi_conf_set_key(model, edit->ssid, ssid_length, edit->passphrase, passphrase_length, edit->automatic, error, error_capacity);
		break;
	case WIFI_STORE_EDIT_ADD:
		applied = wifi_conf_add(model, edit->ssid, ssid_length, edit->passphrase, passphrase_length, edit->automatic, error, error_capacity);
		break;
	case WIFI_STORE_EDIT_MODIFY:
		applied = wifi_conf_modify(model, edit->ssid, ssid_length, edit->passphrase, passphrase_length, edit->automatic, error, error_capacity);
		break;
	case WIFI_STORE_EDIT_DELETE:
		applied = wifi_conf_delete(model, edit->ssid, ssid_length, error, error_capacity);
		break;
	default:
		errno = EINVAL;
		break;
	}

	/* Reports a refused edit with the model's reason. */
	if (applied != 0)
		return -1;

	/* Succeeded: the model holds the change. */
	return 0;
}

/*
 * Applies one edit to the store at a directory as one locked rewrite.
 *
 * The store is read and parsed under its lock, changed, written to a
 * temporary file that is read back and checked, and renamed over the old
 * one.  A refused edit leaves the store as it was.
 */
int
wifi_store_update_at(int directory, const char *target, uid_t uid, gid_t gid,
		     const struct wifi_store_edit *edit, char *error,
		     size_t error_capacity)
{
	int function_result;
	struct stat unexpected;
	struct stat lock_status;
	int close_result;
	int cleanup_result;
	struct wifi_conf_model *model = NULL, staged_model;
	struct stat target_status, staged_status, temporary_status;
	unsigned char *input = NULL, *output = NULL, *staged = NULL;
	size_t input_length = 0, output_length = 0, staged_length = 0;
	char temporary[NAME_MAX + 1U] = "";
	int lock_descriptor = -1, output_descriptor = -1;
	int target_existed = 0, temporary_exists = 0, renamed = 0;
	int failed = 0, saved = 0;
	int cleanup_failed = 0, cleanup_error = 0, cleanup_sanitized = 0;

	wifi_conf_model_init(&staged_model);

	/* Handles an operation failure. */
	if (error != NULL && error_capacity != 0)
		error[0] = '\0';

	/* Handles a failed descriptor store directory operation. */
	if (target == NULL ||
	    descriptor_store_directory(directory, uid, NULL) != 0) {
		saved = errno != 0 ? errno : EINVAL;

		/* Obtains the store error result. */
		function_result = store_error(error, error_capacity, saved,
		    "invalid update request", 0);

		/* Returns the computed result. */
		return function_result;
	}

	/* Refuses an edit without its SSID. */
	if (edit == NULL || edit->ssid == NULL) {
		errno = EINVAL;
		function_result = store_error(error, error_capacity, errno,
		    "invalid update request", 0);
		return function_result;
	}
	lock_descriptor = open_lock(directory, uid, gid, F_WRLCK);

	/* Handles the lock descriptor condition. */
	if (lock_descriptor < 0) {
		/* Obtains the store error result. */
		function_result = store_error(error, error_capacity, errno, "open or lock", 0);

		/* Returns the computed result. */
		return function_result;
	}
	model = malloc(sizeof(*model));
	output = malloc(WIFI_CONF_FILE_MAX + 1U);

	/* Handles the model availability. */
	if (model == NULL || output == NULL) {
		failed = 1;
		saved = ENOMEM;
		goto done;
	}
	wifi_conf_model_init(model);

	/* Handles a failed read checked file operation. */
	if (read_checked_file(directory, target, uid, gid, &input,
	    &input_length, &target_status, WIFI_STORE_TEST_TARGET_OPEN,
	    WIFI_STORE_TEST_TARGET_READ) != 0) {
		/* Handles the reported system error. */
		if (errno != ENOENT) {
			failed = 1;
			saved = errno;
			goto done;
		}
	} else {
		target_existed = 1;

		/* Handles an operation failure. */
		if (WIFI_STORE_FAIL(WIFI_STORE_TEST_PARSE) != 0 ||
		    wifi_conf_parse(input, input_length, model, error,
		    error_capacity) != 0) {
			failed = 1;
			saved = errno;
			goto done;
		}
	}

	/* Handles an operation failure. */
	if (apply_edit(model, edit, error, error_capacity) != 0 ||
	    wifi_conf_serialize(model, output, WIFI_CONF_FILE_MAX + 1U,
	    &output_length, error, error_capacity) != 0) {
		failed = 1;
		saved = errno;
		goto done;
	}
	output_descriptor = open_unique_temporary(directory, uid, gid, temporary,
	    sizeof(temporary), &temporary_status);

	/* Handles the output descriptor condition. */
	if (output_descriptor < 0) {
		failed = 1;
		saved = errno;
		goto done;
	}
	temporary_exists = 1;

	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(WIFI_STORE_TEST_TEMP_WRITE) != 0 ||
	    write_all(output_descriptor, output, output_length) != 0) {
		failed = 1;
		saved = errno;
		goto done;
	}

	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(WIFI_STORE_TEST_TEMP_SYNC) != 0 ||
	    fsync(output_descriptor) != 0) {
		failed = 1;
		saved = errno;
		goto done;
	}

	/* Handles a failed close operation. */
	if (close(output_descriptor) != 0) {
		failed = 1;
		saved = errno;
		output_descriptor = -1;
		goto done;
	}
	output_descriptor = -1;

	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(WIFI_STORE_TEST_TEMP_CLOSE) != 0) {
		failed = 1;
		saved = errno;
		goto done;
	}

	/* Handles a failed read checked file operation. */
	if (read_checked_file(directory, temporary, uid, gid, &staged,
	    &staged_length, &staged_status, WIFI_STORE_TEST_STAGE_OPEN,
	    WIFI_STORE_TEST_STAGE_READ) != 0) {
		failed = 1;
		saved = errno;
		goto done;
	}

	/* Handles the staged length condition. */
	if (staged_length != output_length ||
	    memcmp(staged, output, output_length) != 0) {
		errno = EIO;
		failed = 1;
		saved = errno;
		goto done;
	}

	/* Handles an operation failure. */
	if (WIFI_STORE_FAIL(WIFI_STORE_TEST_STAGE_VALIDATE) != 0 ||
	    wifi_conf_parse(staged, staged_length, &staged_model, error,
	    error_capacity) != 0) {
		failed = 1;
		saved = errno;
		goto done;
	}

	/* Handles a failed named inode matches operation. */
	if (named_inode_matches(directory, temporary, &staged_status, uid,
	    gid) != 0) {
		failed = 1;
		saved = errno;
		goto done;
	}

	/* Handles the target existed condition. */
	if (target_existed) {
		/* Handles a failed named inode matches operation. */
		if (named_inode_matches(directory, target, &target_status, uid,
		    gid) != 0) {
			failed = 1;
			saved = errno;
			goto done;
		}
	} else {
		/* Handles a failed fstatat operation. */
		if (fstatat(directory, target, &unexpected,
		    AT_SYMLINK_NOFOLLOW) == 0) {
			errno = EBUSY;
			failed = 1;
			saved = errno;
			goto done;
		}

		/* Handles the reported system error. */
		if (errno != ENOENT) {
			failed = 1;
			saved = errno;
			goto done;
		}
	}


	/* Handles a failed descriptor regular operation. */
	if (descriptor_regular(lock_descriptor, uid, gid,
	    &lock_status) != 0 ||
	    named_inode_matches(directory, WIFI_STORE_LOCK_TARGET,
	    &lock_status, uid, gid) != 0) {
		failed = 1;
		saved = errno;
		goto done;
	}

	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(WIFI_STORE_TEST_RENAME) != 0 ||
	    renameat(directory, temporary, directory, target) != 0) {
		failed = 1;
		saved = errno;
		goto done;
	}
	temporary_exists = 0;
	renamed = 1;

	/* Handles a failed WIFI STORE FAIL operation. */
	if (WIFI_STORE_FAIL(WIFI_STORE_TEST_DIRECTORY_SYNC) != 0 ||
	    fsync(directory) != 0) {
		failed = 1;
		saved = errno;
		goto done;
	}

done:

	/* Handles the output descriptor condition. */
	if (output_descriptor >= 0) {
		close_result = close(output_descriptor);

		/* Handles an operation failure. */
		if (!failed && close_result != 0) {
			failed = 1;
			saved = errno;
		}
	}

	/* Handles the temporary exists condition. */
	if (temporary_exists) {
		cleanup_result = remove_temporary(directory, temporary,
	    &temporary_status, uid, gid, &cleanup_sanitized);

		/* Handles the cleanup result condition. */
		if (cleanup_result != 0) {
			cleanup_failed = 1;
			cleanup_error = errno;

			/* Handles an operation failure. */
			if (!failed) {
				failed = 1;
				saved = cleanup_error;
			}
		}
	}

	/* Handles the input availability. */
	if (input != NULL) {
		wifi_conf_explicit_clear(input, input_length + 1U);
		free(input);
	}

	/* Handles the staged availability. */
	if (staged != NULL) {
		wifi_conf_explicit_clear(staged, staged_length + 1U);
		free(staged);
	}

	/* Handles the output availability. */
	if (output != NULL) {
		wifi_conf_explicit_clear(output, WIFI_CONF_FILE_MAX + 1U);
		free(output);
	}

	/* Handles the model availability. */
	if (model != NULL) {
		wifi_conf_model_clear(model);
		free(model);
	}
	wifi_conf_model_clear(&staged_model);

	/* Handles an operation failure. */
	if (cleanup_failed) {
		(void)store_cleanup_error(error, error_capacity,
		    saved != 0 ? saved : EIO,
		    cleanup_error != 0 ? cleanup_error : EIO,
		    cleanup_sanitized);
	} else if (failed &&
	    (error == NULL || error_capacity == 0 || error[0] == '\0')) {
		(void)store_error(error, error_capacity,
		    saved != 0 ? saved : EIO,
		    renamed ? "synchronize credential directory" :
		    "publish credential store", renamed);
	}

	/* Obtains the finish lock result. */
	function_result = finish_lock(lock_descriptor, failed, &saved, error,
	    error_capacity);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Wipes a record of what a staged key replaced.
 */
void
wifi_store_undo_clear(
	struct wifi_store_undo *undo)
{
	/* Nothing to wipe without a record. */
	if (undo == NULL)
		return;

	/* The key through volatile stores, then the rest. */
	wifi_conf_explicit_clear(undo->passphrase, sizeof(undo->passphrase));
	undo->existed = 0;
	undo->automatic = 0;
}

/*
 * Saves a key as a manual profile and records what it replaced.
 *
 * The profile is read first (a store that does not exist yet holds
 * nothing), then written with its mode manual, so that the automatic
 * search cannot join the network before the person's own join has shown
 * the key works.  The read and the write are two locked steps, each atomic;
 * the stage as a whole is not one atomic change (the profile could be
 * changed by another process between them), and a failure of the write
 * leaves the store as it was, as the read changes nothing.
 */
int
wifi_store_stage_at(
	int directory,
	const char *target,
	uid_t uid,
	gid_t gid,
	const char *ssid,
	const char *passphrase,
	struct wifi_store_undo *undo,
	char *error,
	size_t error_capacity)
{
	struct wifi_conf_model *model;
	struct wifi_store_undo previous;
	size_t ssid_length;
	size_t passphrase_length;
	size_t index;
	int differs;
	int loaded;
	int saved;
	int result;

	/* A request needs a network, a key and a place for the record. */
	if (ssid == NULL || passphrase == NULL || undo == NULL) {
		errno = EINVAL;
		result = store_error(error, error_capacity, errno, "invalid stage request", 0);
		return result;
	}
	ssid_length = strnlen(ssid, WIFI_CONF_SSID_MAX + 1U);
	passphrase_length = strnlen(passphrase, WIFI_CONF_PASSPHRASE_MAX + 1U);
	memset(&previous, 0, sizeof(previous));

	/* The model holds keys: it is allocated and wiped. */
	model = malloc(sizeof(*model));
	if (model == NULL) {
		result = store_error(error, error_capacity, ENOMEM, "stage key", 0);
		return result;
	}
	wifi_conf_model_init(model);

	/* The profile as it is now; a store that is not there yet holds none. */
	loaded = wifi_store_load_at(directory, target, uid, gid, model, error, error_capacity);
	saved = errno;
	if (loaded != 0 && saved != ENOENT) {
		wifi_conf_model_clear(model);
		free(model);
		errno = saved;
		return -1;
	}
	if (loaded != 0 && error != NULL && error_capacity != 0)
		error[0] = '\0';

	/* What the profile held, if it was saved. */
	if (loaded == 0) {
		for (index = 0; index < model->profile_count; index++) {
			if (model->profiles[index].ssid_length != ssid_length)
				continue;
			differs = memcmp(model->profiles[index].ssid, ssid, ssid_length);
			if (differs != 0)
				continue;
			previous.existed = 1;
			previous.automatic = model->profiles[index].automatic;
			memcpy(previous.passphrase, model->profiles[index].passphrase, model->profiles[index].passphrase_length);
			previous.passphrase[model->profiles[index].passphrase_length] = '\0';
			break;
		}
	}
	wifi_conf_model_clear(model);
	free(model);

	/* The new key, as a manual profile. */
	result = wifi_store_set_key_at(directory, target, uid, gid, ssid, ssid_length, passphrase, passphrase_length, 0, error, error_capacity);
	saved = errno;
	if (result != 0) {
		wifi_store_undo_clear(&previous);
		errno = saved;
		return -1;
	}

	/* Succeeded: the record is handed over. */
	*undo = previous;
	wifi_store_undo_clear(&previous);
	return 0;
}

/*
 * Makes a staged profile automatic, once the join with its key worked.
 *
 * The key stays as it is.  A profile that is no longer there is ENOENT.
 */
int
wifi_store_commit_at(
	int directory,
	const char *target,
	uid_t uid,
	gid_t gid,
	const char *ssid,
	char *error,
	size_t error_capacity)
{
	struct wifi_store_edit edit;
	int result;

	/* A request needs a network. */
	if (ssid == NULL) {
		errno = EINVAL;
		result = store_error(error, error_capacity, errno, "invalid commit request", 0);
		return result;
	}

	/* The mode alone changes (a NULL passphrase keeps the key). */
	edit.kind = WIFI_STORE_EDIT_MODIFY;
	edit.ssid = ssid;
	edit.passphrase = NULL;
	edit.automatic = 1;
	result = wifi_store_update_at(directory, target, uid, gid, &edit, error, error_capacity);
	return result;
}

/*
 * Removes a saved profile; one that is not saved is not an error.
 */
int
wifi_store_forget_at(
	int directory,
	const char *target,
	uid_t uid,
	gid_t gid,
	const char *ssid,
	char *error,
	size_t error_capacity)
{
	struct wifi_store_edit edit;
	int result;
	int saved;

	/* A request needs a network. */
	if (ssid == NULL) {
		errno = EINVAL;
		result = store_error(error, error_capacity, errno, "invalid forget request", 0);
		return result;
	}

	/* The delete; a profile that is not there already is as wanted. */
	edit.kind = WIFI_STORE_EDIT_DELETE;
	edit.ssid = ssid;
	edit.passphrase = NULL;
	edit.automatic = -1;
	result = wifi_store_update_at(directory, target, uid, gid, &edit, error, error_capacity);
	saved = errno;
	if (result != 0 && saved == ENOENT) {
		if (error != NULL && error_capacity != 0)
			error[0] = '\0';
		return 0;
	}
	errno = saved;
	return result;
}

/*
 * Puts a staged profile back as it was, after the join with its key failed.
 *
 * A network that was not saved before is removed (one that is already gone
 * is as wanted); one that was saved gets its earlier key and mode again.
 */
int
wifi_store_rollback_at(
	int directory,
	const char *target,
	uid_t uid,
	gid_t gid,
	const char *ssid,
	const struct wifi_store_undo *undo,
	char *error,
	size_t error_capacity)
{
	struct wifi_store_edit edit;
	char passphrase[WIFI_CONF_PASSPHRASE_MAX + 1U];
	int result;
	int saved;

	/* A request needs a network and the record of what it replaced. */
	if (ssid == NULL || undo == NULL) {
		errno = EINVAL;
		result = store_error(error, error_capacity, errno, "invalid rollback request", 0);
		return result;
	}

	/* A network that was not saved is removed again. */
	if (!undo->existed) {
		result = wifi_store_forget_at(directory, target, uid, gid, ssid, error, error_capacity);
		return result;
	}

	/* A saved network gets its key and its mode back. */
	memcpy(passphrase, undo->passphrase, sizeof(passphrase));
	edit.kind = WIFI_STORE_EDIT_SET;
	edit.ssid = ssid;
	edit.passphrase = passphrase;
	edit.automatic = undo->automatic;
	result = wifi_store_update_at(directory, target, uid, gid, &edit, error, error_capacity);
	saved = errno;
	wifi_conf_explicit_clear(passphrase, sizeof(passphrase));
	errno = saved;
	return result;
}

static int
decimal_id(const unsigned char *text, size_t length, unsigned long *result)
{
	unsigned digit;
	unsigned long value = 0;
	size_t index;

	/* Checks the current data length. */
	if (length == 0)
		return -1;
	for (index = 0; index < length; index++) {
		/* Validates the current text. */
		if (text[index] < '0' || text[index] > '9')
			return -1;
		digit = (unsigned)(text[index] - '0');

		/* Validates the current value. */
		if (value > (ULONG_MAX - digit) / 10UL)
			return -1;
		value = value * 10UL + digit;
	}
	*result = value;
	/* Reports successful completion. */
	return 0;
}

/*
 * Checks that /etc/passwd names the user the library found (selected) as
 * the only holder of uid, with the same name, group and home directory.
 *
 * The check is strict on purpose.  The wifi store keeps a user's networks
 * under that user's home directory, so one uid must map to exactly one
 * account.  libc's getpwuid skips a line it cannot parse and goes on,
 * which could hide a second line for the same uid; this function instead
 * fails on any line with a carriage return or a NUL, a line without seven
 * fields, an id that is not a decimal number, a line that is too long, a
 * file that does not end in a newline, or a uid that appears twice (EEXIST)
 * or not at all (ENOENT).  A damaged passwd file therefore refuses the
 * store and does not guess which account owns it.  Blank lines and lines
 * that begin with '#' are skipped.
 */
static int
strict_passwd_unique(uid_t uid, const struct passwd *selected)
{
	ssize_t count;
	size_t selected_name;
	size_t selected_home;
	size_t field_start[7], field_length[7];
	size_t cursor, line_end, field, start;
	unsigned long record_uid, record_gid;
	unsigned char *bytes = NULL;
	size_t used = 0, line_start = 0, matches = 0;
	int descriptor = -1, saved = 0, result = -1;

	descriptor = open("/etc/passwd", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

	/* Checks the file descriptor. */
	if (descriptor < 0)
		return -1;
	bytes = malloc(WIFI_STORE_PASSWD_FILE_MAX + 1U);

	/* Handles the bytes availability. */
	if (bytes == NULL)
		goto done;
	while (used <= WIFI_STORE_PASSWD_FILE_MAX) {
		count = read(descriptor, bytes + used,
	    WIFI_STORE_PASSWD_FILE_MAX + 1U - used);

		/* Handles the reported system error. */
		if (count < 0 && errno == EINTR)
			continue;

		/* Checks the remaining item count. */
		if (count < 0)
			goto done;

		/* Checks the remaining item count. */
		if (count == 0)
			break;
		used += (size_t)count;
	}

	/* Checks the current capacity usage. */
	if (used > WIFI_STORE_PASSWD_FILE_MAX) {
		errno = EFBIG;
		goto done;
	}
	while (line_start < used) {
		field = 0;


		for (line_end = line_start; line_end < used &&
		     bytes[line_end] != '\n'; line_end++) {
			/* Handles the bytes condition. */
			if (bytes[line_end] == '\0' || bytes[line_end] == '\r') {
				errno = EINVAL;
				goto done;
			}
		}

		/* Handles the line end condition. */
		if (line_end == used ||
		    line_end - line_start + 1U > WIFI_STORE_PASSWD_LINE_MAX) {
			errno = line_end == used ? EINVAL : EOVERFLOW;
			goto done;
		}

		/* Handles the line end condition. */
		if (line_end == line_start || bytes[line_start] == '#') {
			line_start = line_end + 1U;
			continue;
		}
		start = line_start;
		for (cursor = line_start; cursor <= line_end; cursor++) {
			/* Checks the current cursor position. */
			if (cursor != line_end && bytes[cursor] != ':')
				continue;

			/* Handles the field condition. */
			if (field == 7U) {
				errno = EINVAL;
				goto done;
			}
			field_start[field] = start;
			field_length[field] = cursor - start;
			field++;
			start = cursor + 1U;
		}

		/* Handles a failed decimal id operation. */
		if (field != 7U || field_length[0] == 0 ||
		    decimal_id(bytes + field_start[2], field_length[2],
		    &record_uid) != 0 ||
		    decimal_id(bytes + field_start[3], field_length[3],
		    &record_gid) != 0 || record_uid > UINT_MAX ||
		    record_gid > UINT_MAX) {
			errno = EINVAL;
			goto done;
		}

		/* Handles the uid t condition. */
		if ((uid_t)record_uid == uid) {
			selected_name = strlen(selected->pw_name);
			selected_home = strlen(selected->pw_dir);

			matches++;

			/* Handles the selected condition. */
			if (selected->pw_gid != (gid_t)record_gid ||
			    field_length[0] != selected_name ||
			    memcmp(bytes + field_start[0], selected->pw_name,
			    selected_name) != 0 || field_length[5] == 0 ||
			    bytes[field_start[5]] != '/' ||
			    field_length[5] != selected_home ||
			    memcmp(bytes + field_start[5], selected->pw_dir,
			    selected_home) != 0) {
				errno = EINVAL;
				goto done;
			}
		}
		line_start = line_end + 1U;
	}

	/* Handles the matches condition. */
	if (matches != 1U) {
		errno = matches == 0 ? ENOENT : EEXIST;
		goto done;
	}
	result = 0;

done:
	saved = errno;
	(void)close(descriptor);

	/* Handles the bytes availability. */
	if (bytes != NULL) {
		wifi_conf_explicit_clear(bytes, WIFI_STORE_PASSWD_FILE_MAX + 1U);
		free(bytes);
	}
	errno = saved;

	/* Returns the computed result. */
	return result;
}

static int
passwd_store(uid_t uid, char *directory, size_t capacity, gid_t *gid)
{
	struct passwd entry, *found;
	char buffer[WIFI_STORE_PASSWD_BUFFER];
	size_t length;
	int result;

	result = getpwuid_r(uid, &entry, buffer, sizeof(buffer), &found);

	/* Checks the operation result. */
	if (result != 0) {
		errno = result;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the found availability. */
	if (found == NULL) {
		errno = ENOENT;

		/* Reports operation failure. */
		return -1;
	}

	/* Handles the pw name availability. */
	if (found->pw_uid != uid || found->pw_name == NULL ||
	    found->pw_name[0] == '\0' || found->pw_dir == NULL ||
	    found->pw_dir[0] != '/') {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	length = strnlen(found->pw_dir, capacity);

	/* Checks the current data length. */
	if (length == 0 || length == capacity) {
		errno = length == 0 ? EINVAL : ENAMETOOLONG;

		/* Reports operation failure. */
		return -1;
	}
	memcpy(directory, found->pw_dir, length + 1U);
	*gid = found->pw_gid;
	/* Handles a failed strict passwd unique operation. */
	if (strict_passwd_unique(uid, found) != 0)
		return -1;

	/* Reports successful completion. */
	return 0;
}

static int
open_store_directory(const char *path, uid_t uid)
{
	char copy[PATH_MAX];
	char *component, *separator;
	struct stat descriptor_status, named_status;
	size_t length, index;
	int current = -1, next = -1, saved;

	/* Handles the path availability. */
	if (path == NULL || path[0] != '/') {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	length = strnlen(path, sizeof(copy));

	/* Checks the current data length. */
	if (length <= 1U || length == sizeof(copy) || path[length - 1U] == '/') {
		errno = length == sizeof(copy) ? ENAMETOOLONG : EINVAL;

		/* Reports operation failure. */
		return -1;
	}
	for (index = 1U; index < length; index++) {
		/* Handles the path condition. */
		if ((path[index] == '/' && path[index - 1U] == '/') ||
		    (path[index] == '.' &&
		    (index == 1U || path[index - 1U] == '/') &&
		    (index + 1U == length || path[index + 1U] == '/' ||
		    (path[index + 1U] == '.' &&
		    (index + 2U == length || path[index + 2U] == '/'))))) {
			errno = EINVAL;

			/* Reports operation failure. */
			return -1;
		}
	}
	(void)snprintf(copy, sizeof(copy), "%s", path);
	current = open("/", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);

	/* Handles the current condition. */
	if (current < 0)
		goto failed;
	component = copy + 1;
	for (;;) {
		separator = strchr(component, '/');

		/* Handles the separator availability. */
		if (separator != NULL)
			*separator = '\0';
		next = openat(current, component,
		    O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);

		/* Handles the next condition. */
		if (next < 0)
			goto failed;

		/* Handles a failed fstat operation. */
		if (fstat(next, &descriptor_status) != 0)
			goto failed;

		/* Handles a failed S ISDIR operation. */
		if (!S_ISDIR(descriptor_status.st_mode)) {
			errno = ENOTDIR;
			goto failed;
		}

		/* Handles the separator availability. */
		if (separator == NULL) {
			/* Handles a failed descriptor store directory operation. */
			if (descriptor_store_directory(next, uid,
			    &descriptor_status) != 0 ||
			    fstatat(current, component, &named_status,
			    AT_SYMLINK_NOFOLLOW) != 0)
				goto failed;

			/* Handles a failed S ISDIR operation. */
			if (!S_ISDIR(named_status.st_mode) ||
			    !same_inode(&descriptor_status, &named_status)) {
				errno = EBUSY;
				goto failed;
			}
		}

		/* Handles a failed close operation. */
		if (close(current) != 0) {
			saved = errno;
			current = -1;
			errno = saved;
			goto failed;
		}
		current = next;
		next = -1;

		/* Handles the separator availability. */
		if (separator == NULL)
			break;
		component = separator + 1;
	}
	wifi_conf_explicit_clear(copy, sizeof(copy));

	/* Returns the computed result. */
	return current;

failed:
	saved = errno != 0 ? errno : EIO;

	/* Handles the next condition. */
	if (next >= 0)
		(void)close(next);

	/* Handles the current condition. */
	if (current >= 0)
		(void)close(current);
	wifi_conf_explicit_clear(copy, sizeof(copy));
	errno = saved;

	/* Reports operation failure. */
	return -1;
}

#ifdef WIFI_STORE_TESTING
int
wifi_store_test_open_directory(const char *path, uid_t uid)
{
	int function_result;

	/* Obtains the open store directory result. */
	function_result = open_store_directory(path, uid);

	/* Returns the computed result. */
	return function_result;
}
#endif

static int
select_store(
	struct selected_store *selected,
	uid_t uid)
{
	char directory[PATH_MAX] = "";

	memset(selected, 0, sizeof(*selected));
	selected->directory = -1;
	selected->uid = uid;

	/* Handles the uid condition. */
	if (uid == 0) {
		selected->gid = 0;
		selected->target = WIFI_STORE_ROOT_TARGET;
		strcpy(directory, WIFI_STORE_ROOT_DIRECTORY);
	} else {
		/* Handles a failed passwd store operation. */
		if (passwd_store(uid, directory, sizeof(directory),
		    &selected->gid) != 0)

			/* Reports operation failure. */
			return -1;
		selected->target = WIFI_STORE_USER_TARGET;
	}
	selected->directory = open_store_directory(directory, selected->uid);
	wifi_conf_explicit_clear(directory, sizeof(directory));

	/* Handles the selected condition. */
	if (selected->directory < 0)
		return -1;

	/* Reports successful completion. */
	return 0;
}

int
wifi_store_set_key_for_effective_user(const char *ssid,
				      const char *passphrase, int automatic,
				      char *error, size_t error_capacity)
{
	int function_result;
	struct selected_store selected;
	size_t ssid_length, passphrase_length;
	int result, saved;

	/* Handles the ssid availability. */
	if (ssid == NULL || passphrase == NULL) {
		errno = EINVAL;

		/* Obtains the store error result. */
		function_result = store_error(error, error_capacity, errno,
		    "invalid command fields", 0);

		/* Returns the computed result. */
		return function_result;
	}
	ssid_length = strnlen(ssid, WIFI_CONF_SSID_MAX + 1U);
	passphrase_length = strnlen(passphrase,
	    WIFI_CONF_PASSPHRASE_MAX + 1U);

	/* Handles the automatic condition. */
	if (automatic != 0 && automatic != 1) {
		errno = EINVAL;

		/* Obtains the store error result. */
		function_result = store_error(error, error_capacity, errno,
		    "invalid update mode", 0);

		/* Returns the computed result. */
		return function_result;
	}

	/* Handles an operation failure. */
	if (wifi_conf_validate_profile(ssid, ssid_length, passphrase,
	    passphrase_length, error, error_capacity) != 0)

		/* Reports operation failure. */
		return -1;

	/* Handles a failed select store operation. */
	if (select_store(&selected, geteuid()) != 0) {
		/* Obtains the store error result. */
		function_result = store_error(error, error_capacity, errno,
		    "select credential store", 0);

		/* Returns the computed result. */
		return function_result;
	}
	result = wifi_store_set_key_at(selected.directory, selected.target,
	    selected.uid, selected.gid, ssid, ssid_length, passphrase,
	    passphrase_length, automatic, error, error_capacity);
	saved = errno;

	/* Handles a failed close operation. */
	if (close(selected.directory) != 0 && result == 0) {
		saved = errno;
		result = store_error(error, error_capacity, saved,
		    "close credential directory", 0);
	}
	errno = saved;

	/* Returns the computed result. */
	return result;
}

/*
 * Applies one edit to the invoking account's own credential store.
 *
 * The store is the effective UID's: /etc/wifi.conf for root, the passwd
 * home's .wifi.conf for anyone else (HOME is not consulted), so an account
 * only ever changes its own saved networks.
 */
int
wifi_store_edit_for_effective_user(
	const struct wifi_store_edit *edit,
	char *error,
	size_t error_capacity)
{
	struct selected_store selected;
	int selected_error;
	int updated;
	int closed;
	int saved;

	/* Refuses an edit without its SSID. */
	if (edit == NULL || edit->ssid == NULL) {
		errno = EINVAL;
		(void)store_error(error, error_capacity, errno, "invalid command fields", 0);
		return -1;
	}

	/* Opens the invoking account's store directory. */
	selected_error = select_store(&selected, geteuid());
	if (selected_error != 0) {
		(void)store_error(error, error_capacity, errno, "select credential store", 0);
		return -1;
	}

	/* The locked rewrite, then the directory closed (whose failure counts only after a good rewrite). */
	updated = wifi_store_update_at(selected.directory, selected.target, selected.uid, selected.gid, edit, error, error_capacity);
	saved = errno;
	closed = close(selected.directory);
	if (closed != 0 && updated == 0) {
		saved = errno;
		updated = store_error(error, error_capacity, saved, "close credential directory", 0);
	}
	errno = saved;

	/* Reports a refused or failed edit. */
	if (updated != 0)
		return -1;

	/* Succeeded: the store holds the change. */
	return 0;
}

/*
 * Opens the store of one account, runs one operation at it and closes it
 * again; a failed close counts only after a good operation.
 */
static int
store_run(
	uid_t account,
	int (*operation)(int, const char *, uid_t, gid_t, const void *, void *, char *, size_t),
	const void *input,
	void *output,
	char *error,
	size_t error_capacity)
{
	struct selected_store selected;
	int selected_result;
	int closed;
	int result;
	int saved;

	/* The account's store directory. */
	selected_result = select_store(&selected, account);
	if (selected_result != 0) {
		(void)store_error(error, error_capacity, errno, "select credential store", 0);
		return -1;
	}

	/* The operation, then the directory closed. */
	result = operation(selected.directory, selected.target, selected.uid, selected.gid, input, output, error, error_capacity);
	saved = errno;
	closed = close(selected.directory);
	if (closed != 0 && result == 0) {
		saved = errno;
		result = store_error(error, error_capacity, saved, "close credential directory", 0);
	}
	errno = saved;
	return result;
}

/* What a staged operation is given: the network, and for a stage its key. */
struct effective_request {
	const char *ssid;
	const char *passphrase;
	const struct wifi_store_undo *undo;
};

/* Runs wifi_store_stage_at on the store a request names. */
static int
effective_stage(
	int directory,
	const char *target,
	uid_t uid,
	gid_t gid,
	const void *input,
	void *output,
	char *error,
	size_t error_capacity)
{
	const struct effective_request *request;
	int result;

	request = input;
	result = wifi_store_stage_at(directory, target, uid, gid, request->ssid, request->passphrase, output, error, error_capacity);
	return result;
}

/* Runs wifi_store_commit_at on the store a request names. */
static int
effective_commit(
	int directory,
	const char *target,
	uid_t uid,
	gid_t gid,
	const void *input,
	void *output,
	char *error,
	size_t error_capacity)
{
	const struct effective_request *request;
	int result;

	(void)output;
	request = input;
	result = wifi_store_commit_at(directory, target, uid, gid, request->ssid, error, error_capacity);
	return result;
}

/* Runs wifi_store_rollback_at on the store a request names. */
static int
effective_rollback(
	int directory,
	const char *target,
	uid_t uid,
	gid_t gid,
	const void *input,
	void *output,
	char *error,
	size_t error_capacity)
{
	const struct effective_request *request;
	int result;

	(void)output;
	request = input;
	result = wifi_store_rollback_at(directory, target, uid, gid, request->ssid, request->undo, error, error_capacity);
	return result;
}

/* Runs wifi_store_forget_at on the store a request names. */
static int
effective_forget(
	int directory,
	const char *target,
	uid_t uid,
	gid_t gid,
	const void *input,
	void *output,
	char *error,
	size_t error_capacity)
{
	const struct effective_request *request;
	int result;

	(void)output;
	request = input;
	result = wifi_store_forget_at(directory, target, uid, gid, request->ssid, error, error_capacity);
	return result;
}

/* Saves a key as a manual profile in the invoking account's store; undo records what it replaced. */
int
wifi_store_stage_for_effective_user(
	const char *ssid,
	const char *passphrase,
	struct wifi_store_undo *undo,
	char *error,
	size_t error_capacity)
{
	struct effective_request request;
	int result;

	request.ssid = ssid;
	request.passphrase = passphrase;
	request.undo = NULL;
	result = store_run(geteuid(), effective_stage, &request, undo, error, error_capacity);
	return result;
}

/* Makes a staged profile of the invoking account's store automatic. */
int
wifi_store_commit_for_effective_user(
	const char *ssid,
	char *error,
	size_t error_capacity)
{
	struct effective_request request;
	int result;

	request.ssid = ssid;
	request.passphrase = NULL;
	request.undo = NULL;
	result = store_run(geteuid(), effective_commit, &request, NULL, error, error_capacity);
	return result;
}

/* Puts a staged profile of the invoking account's store back as undo says. */
int
wifi_store_rollback_for_effective_user(
	const char *ssid,
	const struct wifi_store_undo *undo,
	char *error,
	size_t error_capacity)
{
	struct effective_request request;
	int result;

	request.ssid = ssid;
	request.passphrase = NULL;
	request.undo = undo;
	result = store_run(geteuid(), effective_rollback, &request, NULL, error, error_capacity);
	return result;
}

/* Removes a profile from the invoking account's store. */
int
wifi_store_forget_for_effective_user(
	const char *ssid,
	char *error,
	size_t error_capacity)
{
	struct effective_request request;
	int result;

	request.ssid = ssid;
	request.passphrase = NULL;
	request.undo = NULL;
	result = store_run(geteuid(), effective_forget, &request, NULL, error, error_capacity);
	return result;
}

/* Removes a profile from the store of one account (the daemon removes a key the network refused, as root). */
int
wifi_store_forget_for_user(
	uid_t uid,
	const char *ssid,
	char *error,
	size_t error_capacity)
{
	struct effective_request request;
	int result;

	request.ssid = ssid;
	request.passphrase = NULL;
	request.undo = NULL;
	result = store_run(uid, effective_forget, &request, NULL, error, error_capacity);
	return result;
}

int
wifi_store_load_for_effective_user(struct wifi_conf_model *model, char *error,
				   size_t error_capacity)
{
	int function_result;

	/* Loads the store selected by the invoking process identity. */
	function_result = wifi_store_load_for_user(
		geteuid(),
		model,
		error,
		error_capacity);

	/* Returns the computed result. */
	return function_result;
}

/* Loads the credential store selected by one authenticated effective UID. */
int
wifi_store_load_for_user(
	uid_t uid,
	struct wifi_conf_model *model,
	char *error,
	size_t error_capacity)
{
	int function_result;
	struct selected_store selected;
	int result, saved;

	/* Handles the model availability. */
	if (model == NULL) {
		errno = EINVAL;

		/* Obtains the store error result. */
		function_result = store_error(error, error_capacity, errno,
		    "invalid load request", 0);

		/* Returns the computed result. */
		return function_result;
	}

	/* Handles a failed select store operation. */
	if (select_store(&selected, uid) != 0) {
		/* Obtains the store error result. */
		function_result = store_error(error, error_capacity, errno,
		    "select credential store", 0);

		/* Returns the computed result. */
		return function_result;
	}
	result = wifi_store_load_at(selected.directory, selected.target,
	    selected.uid, selected.gid, model, error, error_capacity);
	saved = errno;

	/* Handles a failed close operation. */
	if (close(selected.directory) != 0 && result == 0) {
		saved = errno;
		wifi_conf_model_clear(model);
		result = store_error(error, error_capacity, saved,
		    "close credential directory", 0);
	}
	errno = saved;

	/* Returns the computed result. */
	return result;
}
