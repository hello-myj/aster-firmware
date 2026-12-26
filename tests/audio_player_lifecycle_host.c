/* SPDX-License-Identifier: MIT */
/* Drive the real lifecycle code at deterministic return and lock boundaries. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef ASTER_SYSTEM_ESP_IDF
#include "aster_idf_audio.h"
#endif

typedef unsigned TickType_t;
#define portMAX_DELAY UINT32_MAX
#ifdef ASTER_SYSTEM_ESP_IDF
typedef TickType_t wait_t;
#define K_FOREVER portMAX_DELAY
#define K_NO_WAIT 0
#define TICKS(w) (w)
#else
/* Zephyr timeouts have a struct type. */
typedef struct { unsigned ticks; } wait_t;
#define K_FOREVER ((wait_t){portMAX_DELAY})
#define K_NO_WAIT ((wait_t){0})
#define TICKS(w) ((w).ticks)
#endif
#define K_MUTEX_DEFINE(name) pthread_mutex_t name = PTHREAD_MUTEX_INITIALIZER
#define K_KERNEL_STACK_LEN(n) (n)
#define K_KERNEL_STACK_RESERVED 0
#define K_PRIO_PREEMPT(n) (n)
#define K_FP_REGS 0
#define ARG_UNUSED(x) ((void)(x))
struct k_thread {
	void *handle;
	atomic_bool finished;
	void (*entry)(void *, void *, void *);
};
#include "state.inc"

static unsigned play_go, work, allocated, released, joined, locks, delays;
static bool fail_alloc, suspended;
static int join_error;
static _Thread_local bool poll, held;
static pthread_barrier_t race;
static bool pause_poll;

static int k_mutex_lock(pthread_mutex_t *mu, wait_t wait)
{
	assert(mu == &play_life && !held);
	assert(TICKS(wait) == (poll ? 0 : portMAX_DELAY));
	if (poll && pause_poll) {
		pthread_barrier_wait(&race);
		pthread_barrier_wait(&race);
	}
	if (poll && pthread_mutex_trylock(mu))
		return -EBUSY;
	if (!poll)
		assert(!pthread_mutex_lock(mu));
	held = true;
	++locks;
	return 0;
}

static void k_mutex_unlock(pthread_mutex_t *mu)
{
	assert(held && mu == &play_life);
	held = false;
	assert(!pthread_mutex_unlock(mu));
}

static void k_sem_give(unsigned *token) { assert(held); *token = 1; }
static int k_sem_take(unsigned *token, wait_t wait)
{
	assert(held && !TICKS(wait));
	if (!*token)
		return -EAGAIN;
	*token = 0;
	return 0;
}

static void *aster_dram_alloc(size_t n)
{
	assert(held && !play_stack && !play_thread.handle && n == 8192);
	if (fail_alloc)
		return NULL;
	++allocated;
	return malloc(n);
}

static void aster_dram_free(void *stack)
{
	assert(held && stack && stack == play_stack && !play_alive);
	assert(!play_thread.handle && joined == released + 1);
	++released;
	free(stack);
}

static void k_thread_create(struct k_thread *t, void *stack, size_t bytes,
                            void (*entry)(void *, void *, void *),
                            void *a, void *b, void *c, int prio, int flags, wait_t wait)
{
	assert(held && t == &play_thread && !t->handle && stack == play_stack && bytes == 8192);
	assert(!a && !b && !c && prio == 6 && !flags && !TICKS(wait));
	t->handle = t;
	t->entry = entry;
	t->finished = suspended = false;
}
static void k_thread_name_set(struct k_thread *t, const char *name)
{
	assert(t == &play_thread && !strcmp(name, "aster_aplay"));
}

enum { eRunning, eSuspended };
static int eTaskGetState(void *t) { assert(t == &play_thread); return suspended ? eSuspended : eRunning; }
static unsigned xTaskGetTickCount(void) { return delays; }
static void vTaskDelay(unsigned n)
{
	assert(held && !poll && n == 1);
	++delays;
	play_thread.finished = suspended = true;
}
static void vTaskDelete(void *t)
{
	assert(held && t == &play_thread && play_thread.finished && suspended);
	++joined;
}
#define k_thread_join idf_join
#include "join.inc"
#undef k_thread_join
static int k_thread_join(struct k_thread *t, wait_t wait)
{
	assert(held && !play_alive && play_retired && t == &play_thread && t->handle);
	assert(TICKS(wait) == (poll ? 0 : portMAX_DELAY));
	return join_error ? join_error : idf_join(t, TICKS(wait));
}

#include "lifecycle.inc"

static void retire(void)
{
	assert(play_alive && !play_retired && play_thread.handle && play_go);
	unsigned before = work;
	play_thread.entry(NULL, NULL, NULL);
	assert(work == before + 1 && !play_alive && play_retired && !play_go && !held);
}

#ifdef ASTER_SYSTEM_ESP_IDF
static void *maintain(void *unused)
{
	poll = true;
	aster_idf_audio_reap();
	assert(!held);
	poll = false;
	return unused;
}

static void check_poll(void)
{
	maintain(NULL);
	assert(!locks);
	assert(!wake_player());
	unsigned before = locks;
	maintain(NULL);
	assert(locks == before && !released);
	retire();
	maintain(NULL); /* Worker has chosen to exit but is still on its stack. */
	play_thread.finished = true;
	maintain(NULL); /* The IDF trampoline has not yet suspended. */
	assert(!released && !delays);
	suspended = true;
	join_error = -EIO;
	maintain(NULL);
	assert(!released && play_retired && play_stack);
	join_error = 0;
	pthread_t tid;
	assert(!k_mutex_lock(&play_life, K_FOREVER));
	assert(!pthread_create(&tid, NULL, maintain, NULL));
	assert(!pthread_join(tid, NULL)); /* A busy lifecycle lock must not block. */
	assert(!released);
	k_mutex_unlock(&play_life);
	maintain(NULL);
	assert(released == 1 && !play_stack && !play_retired);
	maintain(NULL);
	assert(released == 1 && !delays);

	assert(!wake_player());
	retire();
	play_thread.finished = suspended = true;
	assert(!pthread_barrier_init(&race, NULL, 2));
	pause_poll = true;
	assert(!pthread_create(&tid, NULL, maintain, NULL));
	pthread_barrier_wait(&race); /* Poll saw the old worker, before trylock. */
	assert(!wake_player());
	assert(released == 2 && play_alive && play_stack);
	pthread_barrier_wait(&race);
	assert(!pthread_join(tid, NULL));
	assert(!pthread_barrier_destroy(&race));
	pause_poll = false;
	assert(released == 2 && play_alive && !play_retired && play_go);
	retire();
	play_thread.finished = suspended = true;
	maintain(NULL);
	assert(!play_stack && released == allocated);
}
#endif

int main(void)
{
#ifdef ASTER_SYSTEM_ESP_IDF
	check_poll();
#endif
	assert(!wake_player());
	unsigned before = allocated;
	assert(!wake_player() && allocated == before); /* Already active. */
	retire();
	join_error = -EIO;
	assert(wake_player() == -EIO && play_retired && play_stack && !play_go && !held);
	join_error = 0;
	assert(!wake_player() && delays == 1 && play_alive && allocated == before + 1);
	retire();
	play_thread.finished = suspended = true;
	fail_alloc = true;
	assert(wake_player() == -ENOMEM && !held && !play_retired && !play_stack);
	assert(allocated == joined && joined == released);
}
