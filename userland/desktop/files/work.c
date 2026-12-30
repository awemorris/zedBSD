#include "work.h"
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum work_state { WORK_QUEUED, WORK_RUNNING, WORK_DONE };

struct fm_work {
	struct fm_work_pool *pool;
	struct fm_work *next;
	char *mount;
	enum work_state state;
	int dropped;
	void (*run)(struct fm_work *work, void *record);
	void (*release)(void *record);
	void *record;
};

struct fm_work_pool {
	pthread_mutex_t lock;
	pthread_cond_t queued;
	pthread_cond_t done;
	struct fm_work *first;
	struct fm_work *running;
	unsigned threads;
	unsigned idle;
	unsigned waiting;
	int closed;
	void (*wake)(void *context);
	void *context;
};

static void *work_thread(void *argument);
static struct fm_work *work_take(struct fm_work_pool *pool);
static void work_free(struct fm_work *work);
static void work_pool_free(struct fm_work_pool *pool);
static void work_unlink(struct fm_work **list, struct fm_work *work);

struct fm_work_pool *
fm_work_open(void)
{
	struct fm_work_pool *pool;
	pthread_condattr_t attributes;

	pool = calloc(1, sizeof(*pool));
	if (pool == NULL)
		return NULL;
	pthread_mutex_init(&pool->lock, NULL);
	pthread_condattr_init(&attributes);
	pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	pthread_cond_init(&pool->queued, &attributes);
	pthread_cond_init(&pool->done, &attributes);
	pthread_condattr_destroy(&attributes);
	return pool;
}

void
fm_work_set_wake(struct fm_work_pool *pool, void (*wake)(void *context), void *context)
{
	pthread_mutex_lock(&pool->lock);
	pool->wake = wake;
	pool->context = context;
	pthread_mutex_unlock(&pool->lock);
}

void
fm_work_close(struct fm_work_pool *pool)
{
	unsigned threads;

	if (pool == NULL)
		return;
	pthread_mutex_lock(&pool->lock);
	pool->closed = 1;
	pool->wake = NULL;
	threads = pool->threads;
	pthread_cond_broadcast(&pool->queued);
	pthread_mutex_unlock(&pool->lock);
	if (threads == 0)
		work_pool_free(pool);
}

struct fm_work *
fm_work_start(struct fm_work_pool *pool, const char *mount, int first, void (*run)(struct fm_work *work, void *record), void (*release)(void *record), void *record)
{
	struct fm_work *work;
	struct fm_work **link;
	pthread_attr_t attributes;
	pthread_t thread;
	int error;
	int alone;

	work = calloc(1, sizeof(*work));
	if (work == NULL) {
		release(record);
		return NULL;
	}
	work->mount = strdup(mount);
	if (work->mount == NULL) {
		release(record);
		free(work);
		return NULL;
	}
	work->pool = pool;
	work->run = run;
	work->release = release;
	work->record = record;
	alone = 0;
	pthread_mutex_lock(&pool->lock);
	link = &pool->first;
	if (first == 0) {
		while (*link != NULL)
			link = &(*link)->next;
	}
	work->next = *link;
	*link = work;
	pool->waiting++;
	if (pool->waiting > pool->idle && pool->threads < FM_WORK_THREADS) {
		pthread_attr_init(&attributes);
		pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
		error = pthread_create(&thread, &attributes, work_thread, pool);
		pthread_attr_destroy(&attributes);
		if (error == 0) {
			pool->threads++;
		} else if (pool->threads == 0U) {
			work_unlink(&pool->first, work);
			pool->waiting--;
			work->state = WORK_DONE;
			alone = 1;
		}
	}
	pthread_cond_signal(&pool->queued);
	pthread_mutex_unlock(&pool->lock);
	if (alone != 0)
		run(work, record);
	return work;
}

int
fm_work_wait(struct fm_work *work, unsigned milliseconds)
{
	struct fm_work_pool *pool;
	struct timespec until;
	int error;
	int done;

	pool = work->pool;
	clock_gettime(CLOCK_MONOTONIC, &until);
	until.tv_sec += (time_t)(milliseconds / 1000U);
	until.tv_nsec += (long)(milliseconds % 1000U) * 1000000L;
	if (until.tv_nsec >= 1000000000L) {
		until.tv_sec++;
		until.tv_nsec -= 1000000000L;
	}
	pthread_mutex_lock(&pool->lock);
	error = 0;
	while (work->state != WORK_DONE && error == 0 && milliseconds != 0U)
		error = pthread_cond_timedwait(&pool->done, &pool->lock, &until);
	done = work->state == WORK_DONE;
	pthread_mutex_unlock(&pool->lock);
	return done;
}

void *
fm_work_record(struct fm_work *work)
{
	return work->record;
}

void
fm_work_drop(struct fm_work *work)
{
	struct fm_work_pool *pool;

	if (work == NULL)
		return;
	pool = work->pool;
	pthread_mutex_lock(&pool->lock);
	work->dropped = 1;
	if (work->state == WORK_RUNNING) {
		pthread_mutex_unlock(&pool->lock);
		return;
	}
	if (work->state == WORK_QUEUED) {
		work_unlink(&pool->first, work);
		pool->waiting--;
	}
	pthread_mutex_unlock(&pool->lock);
	work_free(work);
}

int
fm_work_dropped(struct fm_work *work)
{
	int dropped;

	pthread_mutex_lock(&work->pool->lock);
	dropped = work->dropped;
	pthread_mutex_unlock(&work->pool->lock);
	return dropped;
}

void
fm_work_lock(struct fm_work *work)
{
	pthread_mutex_lock(&work->pool->lock);
}

void
fm_work_unlock(struct fm_work *work)
{
	pthread_mutex_unlock(&work->pool->lock);
}

void
fm_work_tell(struct fm_work *work)
{
	struct fm_work_pool *pool;

	pool = work->pool;
	pthread_mutex_lock(&pool->lock);
	if (work->dropped == 0 && pool->wake != NULL)
		pool->wake(pool->context);
	pthread_mutex_unlock(&pool->lock);
}

static void *
work_thread(void *argument)
{
	struct fm_work_pool *pool;
	struct fm_work *work;
	int last;

	pool = argument;
	pthread_mutex_lock(&pool->lock);
	for (;;) {
		work = NULL;
		while (pool->closed == 0) {
			work = work_take(pool);
			if (work != NULL)
				break;
			if (pool->idle != 0U)
				break;
			pool->idle++;
			pthread_cond_wait(&pool->queued, &pool->lock);
			pool->idle--;
		}
		if (work == NULL)
			break;
		work->state = WORK_RUNNING;
		work->next = pool->running;
		pool->running = work;
		pthread_mutex_unlock(&pool->lock);
		work->run(work, work->record);
		pthread_mutex_lock(&pool->lock);
		work_unlink(&pool->running, work);
		work->state = WORK_DONE;
		if (work->dropped != 0) {
			work_free(work);
			continue;
		}
		pthread_cond_broadcast(&pool->done);
		if (pool->wake != NULL)
			pool->wake(pool->context);
	}
	pool->threads--;
	last = pool->threads == 0U;
	pthread_mutex_unlock(&pool->lock);
	if (last != 0)
		work_pool_free(pool);
	return NULL;
}

static struct fm_work *
work_take(struct fm_work_pool *pool)
{
	struct fm_work *work;
	struct fm_work *other;
	unsigned mounts;
	unsigned same;

	for (work = pool->first; work != NULL; work = work->next) {
		mounts = 0U;
		same = 0U;
		for (other = pool->running; other != NULL && work->mount[0] != '\0'; other = other->next) {
			if (other->mount[0] == '\0')
				continue;
			mounts++;
			if (strcmp(other->mount, work->mount) == 0)
				same++;
		}
		if (mounts >= FM_WORK_MOUNT_THREADS || same >= FM_WORK_ONE_MOUNT)
			continue;
		work_unlink(&pool->first, work);
		pool->waiting--;
		return work;
	}
	return NULL;
}

static void
work_free(struct fm_work *work)
{
	work->release(work->record);
	free(work->mount);
	free(work);
}

static void
work_pool_free(struct fm_work_pool *pool)
{
	pthread_cond_destroy(&pool->done);
	pthread_cond_destroy(&pool->queued);
	pthread_mutex_destroy(&pool->lock);
	free(pool);
}

static void
work_unlink(struct fm_work **list, struct fm_work *work)
{
	while (*list != NULL && *list != work)
		list = &(*list)->next;
	if (*list == work)
		*list = work->next;
}
