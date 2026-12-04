/* Condition variables (src/runtime_mutex.c): a wakeup that finds no waiter before the first wait is
 * kept for it (and lost after one, as in POSIX),
 * a signal releases only the waiters that were there when it came, a destroy waits for released
 * waiters to leave, and timed waits still time out. */
#include "../src/runtime_mutex.c"
#include <assert.h>
#include <sched.h>

void *runtime_low_alloc(size_t size) { return calloc(1, size); }
void runtime_low_free(void *pointer) { free(pointer); }
uint64_t runtime_wait_begin(void) { return 0; }
void runtime_wait_end(const char *what, uint64_t start, const char *detail, long long arg) { (void)what; (void)start; (void)detail; (void)arg; }
const char *runtime_thread_name(void) { return "test"; }

#define TIMEDOUT ((int32_t)UINT32_C(0x8002003c))
#define ERR(e) ((int32_t)(UINT32_C(0x80020000) | (e)))

static GuestMutex *m;
static GuestCond *c;

static unsigned waiting(void) {
    pthread_mutex_lock(&c->gate);
    const unsigned n = c->waiters - c->released;
    pthread_mutex_unlock(&c->gate);
    return n;
}
static void wait_for_waiters(unsigned n) { while (waiting() < n) sched_yield(); }

/* NP Toolkit's start: the worker signals without the mutex, possibly before the wait. */
static void *signaller(void *arg) {
    for (int i = (int)(uintptr_t)arg % 3; i > 0; --i) sched_yield();
    assert(cond_signal(&c) == 0);
    return NULL;
}
static int32_t waited;
static void *waiter(void *arg) {
    (void)arg;
    assert(mutex_lock(&m) == 0);
    waited = cond_wait(&c, &m);
    assert(mutex_unlock(&m) == 0);
    return NULL;
}

int main(void) {
    assert(mutex_init(&m, NULL, NULL) == 0);
    assert(cond_init(&c, NULL, NULL) == 0);

    /* A signal with no waiter is kept: the next wait returns at once, still holding the mutex. */
    assert(cond_signal(&c) == 0);
    assert(mutex_lock(&m) == 0);
    assert(cond_wait(&c, &m) == 0);
    assert(cond_timedwait(&c, &m, 20000) == TIMEDOUT); /* kept once only */
    assert(mutex_unlock(&m) == 0);
    assert(mutex_unlock(&m) == ERR(1));                  /* errorcheck: the wait left it unlocked */

    /* Once waited on, a wakeup with no waiter is lost: kept, a stale one returned a later wait early. */
    assert(cond_signal(&c) == 0 && !c->kept);
    assert(mutex_lock(&m) == 0);
    assert(cond_timedwait(&c, &m, 20000) == TIMEDOUT);
    assert(mutex_unlock(&m) == 0);
    assert(cond_destroy(&c) == 0 && !c);

    /* A new condition variable, lock, start a thread that signals unlocked, wait once: never hangs,
     * whoever runs first. */
    for (uintptr_t i = 0; i < 3000; ++i) {
        pthread_t t;
        assert(cond_init(&c, NULL, NULL) == 0);
        assert(mutex_lock(&m) == 0);
        assert(pthread_create(&t, NULL, signaller, (void *)i) == 0);
        assert(cond_wait(&c, &m) == 0);
        assert(mutex_unlock(&m) == 0);
        pthread_join(t, NULL);
        assert(!c->kept && cond_destroy(&c) == 0);
    }
    assert(cond_init(&c, NULL, NULL) == 0);

    /* A signal releases the waiter that was there; a waiter after it cannot take that release. */
    pthread_t a;
    assert(pthread_create(&a, NULL, waiter, NULL) == 0);
    wait_for_waiters(1);
    assert(mutex_lock(&m) == 0);
    assert(cond_signal(&c) == 0);
    assert(cond_timedwait(&c, &m, 50000) == TIMEDOUT);
    assert(mutex_unlock(&m) == 0);
    pthread_join(a, NULL);
    assert(waited == 0 && !c->kept && !c->waiters && !c->released);

    /* Destroy: EBUSY while a waiter is blocked; after a broadcast it succeeds and the last waiter
     * to leave frees it. */
    pthread_t w[3];
    for (int i = 0; i < 3; ++i) assert(pthread_create(&w[i], NULL, waiter, NULL) == 0);
    wait_for_waiters(3);
    GuestCond *same = c;
    assert(cond_destroy(&same) == ERR(16) && same == c);
    assert(mutex_lock(&m) == 0);
    assert(cond_broadcast(&c) == 0);
    GuestCond *gone = c;
    assert(cond_destroy(&gone) == 0 && !gone);
    assert(mutex_unlock(&m) == 0);
    for (int i = 0; i < 3; ++i) pthread_join(w[i], NULL);
    assert(waited == 0);

    /* Waiting without owning an errorcheck mutex fails and waits for nothing. */
    assert(cond_init(&c, NULL, NULL) == 0);
    assert(cond_wait(&c, &m) == ERR(1) && !c->waiters);
    assert(cond_destroy(&c) == 0 && !c);
    assert(mutex_destroy(&m) == 0);
    puts("cond tests passed");
    return 0;
}
