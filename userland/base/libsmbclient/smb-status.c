/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The NTSTATUS values a server answers with (MS-ERREF 2.3.1), each with the
 * errno value this client gives for it and its name for a log.
 */

#include <errno.h>
#include <stddef.h>

#include "smb-client.h"

/* A status, the errno value for it and its name. */
struct smb_status_entry {
	uint32_t status;
	int error;
	const char *name;
};

/*
 * Every status that has a name here, sorted by its value for the search.  A
 * status that the client handles before this table (the end of a file or of
 * a listing, a message that needs more, a pending answer) has EIO: arriving
 * here with one is a mistake.
 */
static const struct smb_status_entry smb_status_table[] = {
	{ 0x00000000U, 0, "STATUS_SUCCESS" },
	{ 0x00000103U, EIO, "STATUS_PENDING" },
	{ 0x80000005U, EIO, "STATUS_BUFFER_OVERFLOW" },
	{ 0x80000006U, EIO, "STATUS_NO_MORE_FILES" },
	{ 0x8000002dU, EOPNOTSUPP, "STATUS_STOPPED_ON_SYMLINK" },
	{ 0xc0000002U, EOPNOTSUPP, "STATUS_NOT_IMPLEMENTED" },
	{ 0xc0000003U, EOPNOTSUPP, "STATUS_INVALID_INFO_CLASS" },
	{ 0xc0000008U, ENOTCONN, "STATUS_INVALID_HANDLE" },
	{ 0xc000000dU, EINVAL, "STATUS_INVALID_PARAMETER" },
	{ 0xc000000fU, ENOENT, "STATUS_NO_SUCH_FILE" },
	{ 0xc0000010U, EOPNOTSUPP, "STATUS_INVALID_DEVICE_REQUEST" },
	{ 0xc0000011U, EIO, "STATUS_END_OF_FILE" },
	{ 0xc0000016U, EIO, "STATUS_MORE_PROCESSING_REQUIRED" },
	{ 0xc0000017U, EIO, "STATUS_NO_MEMORY" },
	{ 0xc0000022U, EACCES, "STATUS_ACCESS_DENIED" },
	{ 0xc0000033U, EINVAL, "STATUS_OBJECT_NAME_INVALID" },
	{ 0xc0000034U, ENOENT, "STATUS_OBJECT_NAME_NOT_FOUND" },
	{ 0xc0000035U, EEXIST, "STATUS_OBJECT_NAME_COLLISION" },
	{ 0xc0000039U, EINVAL, "STATUS_OBJECT_PATH_INVALID" },
	{ 0xc000003aU, ENOENT, "STATUS_OBJECT_PATH_NOT_FOUND" },
	{ 0xc000003bU, EINVAL, "STATUS_OBJECT_PATH_SYNTAX_BAD" },
	{ 0xc000003eU, EIO, "STATUS_DATA_ERROR" },
	{ 0xc0000043U, EBUSY, "STATUS_SHARING_VIOLATION" },
	{ 0xc0000044U, EDQUOT, "STATUS_QUOTA_EXCEEDED" },
	{ 0xc000004fU, EOPNOTSUPP, "STATUS_EAS_NOT_SUPPORTED" },
	{ 0xc0000054U, EBUSY, "STATUS_FILE_LOCK_CONFLICT" },
	{ 0xc0000055U, EBUSY, "STATUS_LOCK_NOT_GRANTED" },
	{ 0xc0000056U, EBUSY, "STATUS_DELETE_PENDING" },
	{ 0xc000005eU, EPERM, "STATUS_NO_LOGON_SERVERS" },
	{ 0xc0000061U, EACCES, "STATUS_PRIVILEGE_NOT_HELD" },
	{ 0xc0000064U, EPERM, "STATUS_NO_SUCH_USER" },
	{ 0xc000006aU, EPERM, "STATUS_WRONG_PASSWORD" },
	{ 0xc000006dU, EPERM, "STATUS_LOGON_FAILURE" },
	{ 0xc000006eU, EPERM, "STATUS_ACCOUNT_RESTRICTION" },
	{ 0xc000006fU, EPERM, "STATUS_INVALID_LOGON_HOURS" },
	{ 0xc0000070U, EPERM, "STATUS_INVALID_WORKSTATION" },
	{ 0xc0000071U, EPERM, "STATUS_PASSWORD_EXPIRED" },
	{ 0xc0000072U, EPERM, "STATUS_ACCOUNT_DISABLED" },
	{ 0xc000007fU, ENOSPC, "STATUS_DISK_FULL" },
	{ 0xc000009aU, EIO, "STATUS_INSUFFICIENT_RESOURCES" },
	{ 0xc00000a2U, EROFS, "STATUS_MEDIA_WRITE_PROTECTED" },
	{ 0xc00000a3U, EIO, "STATUS_DEVICE_NOT_READY" },
	{ 0xc00000b5U, ETIMEDOUT, "STATUS_IO_TIMEOUT" },
	{ 0xc00000baU, EISDIR, "STATUS_FILE_IS_A_DIRECTORY" },
	{ 0xc00000bbU, EOPNOTSUPP, "STATUS_NOT_SUPPORTED" },
	{ 0xc00000c3U, EIO, "STATUS_INVALID_NETWORK_RESPONSE" },
	{ 0xc00000c4U, ENOTCONN, "STATUS_UNEXPECTED_NETWORK_ERROR" },
	{ 0xc00000c9U, ENOTCONN, "STATUS_NETWORK_NAME_DELETED" },
	{ 0xc00000caU, EACCES, "STATUS_NETWORK_ACCESS_DENIED" },
	{ 0xc00000ccU, ENOENT, "STATUS_BAD_NETWORK_NAME" },
	{ 0xc00000d0U, ENOTCONN, "STATUS_REQUEST_NOT_ACCEPTED" },
	{ 0xc00000d4U, EINVAL, "STATUS_NOT_SAME_DEVICE" },
	{ 0xc00000d6U, ENOTCONN, "STATUS_VIRTUAL_CIRCUIT_CLOSED" },
	{ 0xc0000101U, ENOTEMPTY, "STATUS_DIRECTORY_NOT_EMPTY" },
	{ 0xc0000103U, ENOTDIR, "STATUS_NOT_A_DIRECTORY" },
	{ 0xc0000106U, ENAMETOOLONG, "STATUS_NAME_TOO_LONG" },
	{ 0xc000011fU, EIO, "STATUS_TOO_MANY_OPENED_FILES" },
	{ 0xc0000120U, ECANCELED, "STATUS_CANCELLED" },
	{ 0xc0000121U, EACCES, "STATUS_CANNOT_DELETE" },
	{ 0xc0000128U, ENOTCONN, "STATUS_FILE_CLOSED" },
	{ 0xc000015bU, EPERM, "STATUS_LOGON_TYPE_NOT_GRANTED" },
	{ 0xc000018dU, EPERM, "STATUS_TRUSTED_RELATIONSHIP_FAILURE" },
	{ 0xc0000193U, EPERM, "STATUS_ACCOUNT_EXPIRED" },
	{ 0xc000019cU, EOPNOTSUPP, "STATUS_FS_DRIVER_REQUIRED" },
	{ 0xc0000203U, ENOTCONN, "STATUS_USER_SESSION_DELETED" },
	{ 0xc0000205U, EIO, "STATUS_INSUFF_SERVER_RESOURCES" },
	{ 0xc0000224U, EPERM, "STATUS_PASSWORD_MUST_CHANGE" },
	{ 0xc0000225U, ENOENT, "STATUS_NOT_FOUND" },
	{ 0xc0000234U, EPERM, "STATUS_ACCOUNT_LOCKED_OUT" },
	{ 0xc0000236U, ENOTCONN, "STATUS_CONNECTION_REFUSED" },
	{ 0xc0000257U, EOPNOTSUPP, "STATUS_PATH_NOT_COVERED" },
	{ 0xc0000265U, EIO, "STATUS_TOO_MANY_LINKS" },
	{ 0xc000026dU, EOPNOTSUPP, "STATUS_DFS_UNAVAILABLE" },
	{ 0xc0000279U, EOPNOTSUPP, "STATUS_IO_REPARSE_TAG_NOT_HANDLED" },
	{ 0xc0000280U, EOPNOTSUPP, "STATUS_REPARSE_POINT_NOT_RESOLVED" },
	{ 0xc0000281U, EOPNOTSUPP, "STATUS_DIRECTORY_IS_A_REPARSE_POINT" },
	{ 0xc00002feU, ENOTCONN, "STATUS_SHUTDOWN_IN_PROGRESS" },
	{ 0xc000035cU, ENOTCONN, "STATUS_NETWORK_SESSION_EXPIRED" },
	{ 0xc0000418U, EPERM, "STATUS_NTLM_BLOCKED" },
	{ 0xc0000467U, EIO, "STATUS_FILE_NOT_AVAILABLE" },
	{ 0xc0000802U, EDQUOT, "STATUS_DISK_QUOTA_EXCEEDED" },
	{ 0xc0000904U, EFBIG, "STATUS_FILE_TOO_LARGE" }
};

/* The number of the statuses. */
#define SMB_STATUS_COUNT	(sizeof(smb_status_table) / sizeof(smb_status_table[0]))

static const struct smb_status_entry *smb_status_find(uint32_t status);

/*
 * The errno value for a status.
 */
int
smb_status_errno(
	uint32_t status)
{
	const struct smb_status_entry *entry;

	/* Looks the status up; one that is not known is an I/O error. */
	entry = smb_status_find(status);
	if (entry == NULL)
		return EIO;

	/* Reports its errno value. */
	return entry->error;
}

/*
 * The name of a status for a log.
 */
const char *
smb_status_name(
	uint32_t status)
{
	const struct smb_status_entry *entry;

	/* Looks the status up; one that is not known has no name. */
	entry = smb_status_find(status);
	if (entry == NULL)
		return NULL;

	/* Reports the name. */
	return entry->name;
}

/* The row of a status in the sorted table, or NULL. */
static const struct smb_status_entry *
smb_status_find(
	uint32_t status)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Halves the range of the table until the status is found or the range is empty. */
	low = 0;
	high = SMB_STATUS_COUNT;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (smb_status_table[middle].status == status)
			return &smb_status_table[middle];
		if (smb_status_table[middle].status < status)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Not in the table. */
	return NULL;
}
