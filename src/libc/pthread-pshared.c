/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The process-shared attribute getters of the thread synchronization
 * attribute objects.
 *
 * They only read a field of the attribute object, so they need no system
 * call and are kept apart from pthread.c, which a host test cannot link.
 */

#include <errno.h>
#include <pthread.h>

/*
 * Reads the process-shared attribute of a mutex attribute object.
 *
 * attr is the attribute object to read and pshared receives
 * PTHREAD_PROCESS_PRIVATE or PTHREAD_PROCESS_SHARED.  Returns 0 on success.
 * Returns EINVAL, and writes nothing, when attr or pshared is NULL.
 * Specified by POSIX.1-2024 XSH pthread_mutexattr_getpshared.
 */
int
pthread_mutexattr_getpshared(
	const pthread_mutexattr_t *attr,
	int *pshared)
{
	/* Refuses a missing attribute object or a missing place for the answer. */
	if (attr == NULL || pshared == NULL)
		return EINVAL;

	/* Hands the stored attribute to the caller. */
	*pshared = (int)attr->pshared;

	/* Reports that the attribute was read. */
	return 0;
}

/*
 * Reads the process-shared attribute of a condition variable attribute object.
 *
 * attr is the attribute object to read and pshared receives
 * PTHREAD_PROCESS_PRIVATE or PTHREAD_PROCESS_SHARED.  Returns 0 on success.
 * Returns EINVAL, and writes nothing, when attr or pshared is NULL.
 * Specified by POSIX.1-2024 XSH pthread_condattr_getpshared.
 */
int
pthread_condattr_getpshared(
	const pthread_condattr_t *attr,
	int *pshared)
{
	/* Refuses a missing attribute object or a missing place for the answer. */
	if (attr == NULL || pshared == NULL)
		return EINVAL;

	/* Hands the stored attribute to the caller. */
	*pshared = (int)attr->pshared;

	/* Reports that the attribute was read. */
	return 0;
}

/*
 * Reads the process-shared attribute of a read-write lock attribute object.
 *
 * attr is the attribute object to read and pshared receives
 * PTHREAD_PROCESS_PRIVATE or PTHREAD_PROCESS_SHARED.  Returns 0 on success.
 * Returns EINVAL, and writes nothing, when attr or pshared is NULL.
 * Specified by POSIX.1-2024 XSH pthread_rwlockattr_getpshared.
 */
int
pthread_rwlockattr_getpshared(
	const pthread_rwlockattr_t *attr,
	int *pshared)
{
	/* Refuses a missing attribute object or a missing place for the answer. */
	if (attr == NULL || pshared == NULL)
		return EINVAL;

	/* Hands the stored attribute to the caller. */
	*pshared = (int)attr->pshared;

	/* Reports that the attribute was read. */
	return 0;
}

/*
 * Reads the process-shared attribute of a barrier attribute object.
 *
 * attr is the attribute object to read and pshared receives
 * PTHREAD_PROCESS_PRIVATE or PTHREAD_PROCESS_SHARED.  Returns 0 on success.
 * Returns EINVAL, and writes nothing, when attr or pshared is NULL.
 * Specified by POSIX.1-2024 XSH pthread_barrierattr_getpshared.
 */
int
pthread_barrierattr_getpshared(
	const pthread_barrierattr_t *attr,
	int *pshared)
{
	/* Refuses a missing attribute object or a missing place for the answer. */
	if (attr == NULL || pshared == NULL)
		return EINVAL;

	/* Hands the stored attribute to the caller. */
	*pshared = (int)attr->pshared;

	/* Reports that the attribute was read. */
	return 0;
}
