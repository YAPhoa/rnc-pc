/* Guest mutex handles backed by host pthreads. */
#define _GNU_SOURCE
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <errno.h>
#include <time.h>
#include <stddef.h>
typedef struct { int type; } GuestAttr;
/* Linked libc marks its heap mutex at guest offset 0x20. Guest fields must not
 * overlap the host pthread object, whose size and layout vary by platform. */
typedef struct {
    unsigned char guest_reserved[0x20];
    uint32_t libc_flags;
    pthread_mutex_t native;
    unsigned users; /* holders and waiters: destroy returns EBUSY while any remain */
} GuestMutex;
_Static_assert(offsetof(GuestMutex,libc_flags)==0x20,"Guest libc mutex flags offset");
static size_t created, locks, unlocks;
/* RNC_TRACE_CONDS=1: the first 20000 mutex and condition variable calls on stderr (thread, call,
 * handle, result), to see a start-up handshake that hangs. A comma list of thread name prefixes
 * (RNC_TRACE_CONDS=main,Toolkit) keeps only those threads' calls. */
static int trace_sync(void) {
    static const char *only;
    static int on = -1;
    if (__atomic_load_n(&on, __ATOMIC_ACQUIRE) < 0) {
        const char *value = getenv("RNC_TRACE_CONDS");
        only = value && strcmp(value, "1") ? value : NULL;
        __atomic_store_n(&on, value != NULL, __ATOMIC_RELEASE);
    }
    if (!on) return 0;
    if (only) {
        const char *name = runtime_thread_name(), *p = only;
        int match = 0;
        while (*p && !match) {
            const size_t n = strcspn(p, ",");
            match = n && !strncmp(name, p, n);
            p += n + (p[n] == ',');
        }
        if (!match) return 0;
    }
    static unsigned events;
    return __atomic_load_n(&events, __ATOMIC_RELAXED) < 20000 && __atomic_fetch_add(&events, 1, __ATOMIC_RELAXED) < 20000;
}
#define TRACE_SYNC(call, handle, other, result) do { if (trace_sync()) \
    fprintf(stderr, "Sync: %-20s %-12s %p %p -> %#x\n", runtime_thread_name(), call, \
            (void *)(handle), (void *)(other), (unsigned)(result)); } while (0)
static int32_t orbis_error(int e) {
    if (!e) return 0;
    unsigned code;
    switch (e) {
    case EPERM: code=1; break;
    case ENOMEM: code=12; break;
    case EBUSY: code=16; break;
    case EINVAL: code=22; break;
    case EAGAIN: code=35; break;
    case EDEADLK: code=11; break;
    default: fprintf(stderr, "STOP: unmapped host pthread error %d\n", e); fflush(NULL); _Exit(21);
    }
    return (int32_t)(UINT32_C(0x80020000) | code);
}
static ABI int32_t attr_init(GuestAttr **out) {
    if (!out) return orbis_error(EINVAL);
    GuestAttr *attr = runtime_low_alloc(sizeof(*attr));
    if (!attr) return orbis_error(ENOMEM);
    attr->type = 1; *out = attr; return 0;
}
static ABI int32_t attr_type(GuestAttr **attr, int type) {
    if (!attr || !*attr || type < 1 || type > 4) return orbis_error(EINVAL);
    (*attr)->type = type; return 0;
}
/* Priority protocols need a PS4 scheduler; the value is validated and recorded only. */
static ABI int32_t attr_protocol(GuestAttr **attr, int protocol) {
    if (!attr || !*attr || protocol < 0 || protocol > 2) return orbis_error(EINVAL);
    return 0;
}
static ABI int32_t attr_destroy(GuestAttr **attr) {
    if (!attr || !*attr) return orbis_error(EINVAL);
    runtime_low_free(*attr); *attr = NULL; return 0;
}
static ABI int32_t mutex_init(GuestMutex **out, GuestAttr **attr, const char *name) {
    (void)name;
    if (!out || (attr && !*attr)) return orbis_error(EINVAL);
    int type = attr ? (*attr)->type : 1;
    if (type < 1 || type > 4) return orbis_error(EINVAL);
    GuestMutex *mutex = runtime_low_alloc(sizeof(*mutex));
    if (!mutex) return orbis_error(ENOMEM);
    pthread_mutexattr_t native_attr;
    int e = pthread_mutexattr_init(&native_attr);
    if (e) { runtime_low_free(mutex); return orbis_error(e); }
    int native_type = type == 2 ? PTHREAD_MUTEX_RECURSIVE : type == 3 ? PTHREAD_MUTEX_NORMAL : PTHREAD_MUTEX_ERRORCHECK;
    e = pthread_mutexattr_settype(&native_attr, native_type);
    if (!e) e = pthread_mutex_init(&mutex->native, &native_attr);
    pthread_mutexattr_destroy(&native_attr);
    if (e) { runtime_low_free(mutex); return orbis_error(e); }
    *out = mutex; ++created; return 0;
}
static pthread_mutex_t static_init = PTHREAD_MUTEX_INITIALIZER;
/* Statically initialized handles (0/1) are created once, even under contention. */
static int32_t ensure_mutex(GuestMutex **mutex) {
    if (!mutex) return orbis_error(EINVAL);
    uintptr_t value = __atomic_load_n((uintptr_t *)mutex, __ATOMIC_ACQUIRE);
    if (value == 2) return orbis_error(EINVAL);
    if (value >= 2) return 0;
    pthread_mutex_lock(&static_init);
    int32_t e = 0;
    if ((uintptr_t)*mutex < 2) {
        GuestMutex *created_mutex = NULL;
        e = mutex_init(&created_mutex, NULL, NULL);
        if (!e) __atomic_store_n(mutex, created_mutex, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&static_init);
    return e;
}
static ABI int32_t mutex_lock(GuestMutex **mutex) {
    int32_t e = ensure_mutex(mutex);
    if (e) return e;
    GuestMutex *value=*mutex;
    __atomic_add_fetch(&value->users,1,__ATOMIC_ACQ_REL);
    const uint64_t wait_start = runtime_wait_begin();
    e = orbis_error(pthread_mutex_lock(&value->native));
    runtime_wait_end("mutex lock", wait_start, "mutex", (long long)(uintptr_t)value);
    TRACE_SYNC("lock", value, NULL, e);
    if (e) __atomic_sub_fetch(&value->users,1,__ATOMIC_RELEASE);
    if (!e) ++locks;
    return e;
}
static ABI int32_t mutex_trylock(GuestMutex **mutex) {
    int32_t e = ensure_mutex(mutex);
    if (e) return e;
    GuestMutex *value=*mutex;
    __atomic_add_fetch(&value->users,1,__ATOMIC_ACQ_REL);
    e = orbis_error(pthread_mutex_trylock(&value->native));
    TRACE_SYNC("trylock", value, NULL, e);
    if (e) __atomic_sub_fetch(&value->users,1,__ATOMIC_RELEASE);
    if (!e) ++locks;
    return e;
}
static ABI int32_t mutex_unlock(GuestMutex **mutex) {
    if (!mutex || (uintptr_t)*mutex == 2) return orbis_error(EINVAL);
    if ((uintptr_t)*mutex < 2) return orbis_error(EPERM);
    GuestMutex *value=*mutex;
    if (!__atomic_load_n(&value->users,__ATOMIC_ACQUIRE)) return orbis_error(EPERM);
    int32_t e = orbis_error(pthread_mutex_unlock(&value->native));
    TRACE_SYNC("unlock", value, NULL, e);
    if (!e) {
        __atomic_sub_fetch(&value->users,1,__ATOMIC_RELEASE);
        ++unlocks;
    }
    return e;
}
static ABI int32_t mutex_destroy(GuestMutex **mutex) {
    if (!mutex || (uintptr_t)*mutex == 2) return orbis_error(EINVAL);
    if ((uintptr_t)*mutex < 2) return 0;
    /* Winpthreads permits destroying locked mutexes; retain owners and waiters. */
    if (__atomic_load_n(&(*mutex)->users,__ATOMIC_ACQUIRE)) return orbis_error(EBUSY);
    int e = pthread_mutex_destroy(&(*mutex)->native);
    if (!e) { runtime_low_free(*mutex); *mutex = (GuestMutex *)(uintptr_t)2; }
    return orbis_error(e);
}
static int deadline_after(struct timespec *end, uint64_t usec) {
    if (clock_gettime(CLOCK_REALTIME, end)) return errno;
    uint64_t ns = (uint64_t)end->tv_nsec + (usec % 1000000) * 1000;
    end->tv_sec += (time_t)(usec / 1000000 + ns / 1000000000);
    end->tv_nsec = (long)(ns % 1000000000);
    return 0;
}
static int32_t timed_error(int e) { return e == ETIMEDOUT ? (int32_t)UINT32_C(0x8002003c) : orbis_error(e); }
static ABI int32_t mutex_timedlock(GuestMutex **mutex, uint32_t usec) {
    int32_t e = ensure_mutex(mutex);
    if (e) return e;
    struct timespec end;
    if (deadline_after(&end, usec)) return orbis_error(EINVAL);
    GuestMutex *value=*mutex;
    __atomic_add_fetch(&value->users,1,__ATOMIC_ACQ_REL);
    e = timed_error(pthread_mutex_timedlock(&value->native, &end));
    if (e) __atomic_sub_fetch(&value->users,1,__ATOMIC_RELEASE);
    if (!e) ++locks;
    return e;
}
/* Condition variables: opaque handles with a host mutex (`gate`) and pthread_cond of their own
 * (CLOCK_REALTIME, like FreeBSD's default); the guest mutex is released and taken again around the
 * wait, as pthread_cond_wait does.
 *
 * A wakeup that finds no waiter before the condition variable's first wait is kept for that wait,
 * which then returns at once (to code that waits for a condition, a spurious wakeup, which POSIX
 * allows). Code that signals without holding the mutex loses its wakeup otherwise when it runs
 * before the waiter is blocked: NP Toolkit's start (1.00 0x20e8545) locks, creates its
 * 'Toolkit::NP' worker and waits once on a new condition variable, with no condition; the worker
 * signals without the mutex as soon as it runs. On the PS4 it runs only after the wait; here it
 * sometimes ran first, and the game hung at the start with the splash screen up.
 * Once it has been waited on, a wakeup with no waiter is lost, as POSIX has it: kept there, a stale
 * one made a later wait return early, and the game never loaded the save's level (black screen).
 * A waiter counts itself under the gate before it lets the guest mutex go, so a wakeup either sees
 * it or comes before it.
 *
 * Wakeups are generations: signal releases one waiter that was there when it came, broadcast all of
 * them; a later waiter cannot take theirs. A destroy that finds released waiters still leaving
 * leaves the free to the last of them; one with waiters still blocked returns EBUSY. */
typedef struct {
    pthread_mutex_t gate;
    pthread_cond_t native;
    unsigned waiters;  /* threads in the wait, under the gate */
    unsigned released; /* of them, released by a signal or broadcast and not yet gone */
    unsigned gen;      /* wakeup generation: a waiter can take a release of a later one only */
    int kept, deleted;
    int waited; /* a wait has begun: no more wakeups kept */
} GuestCond;
static size_t conds, waits, wakeups;
static ABI int32_t cond_init(GuestCond **out, void **attr, const char *name) {
    (void)attr; (void)name;
    if (!out) return orbis_error(EINVAL);
    GuestCond *c = runtime_low_alloc(sizeof(*c));
    if (!c) return orbis_error(ENOMEM);
    memset(c, 0, sizeof(*c));
    int e = pthread_mutex_init(&c->gate, NULL);
    if (!e && (e = pthread_cond_init(&c->native, NULL))) pthread_mutex_destroy(&c->gate);
    if (e) { runtime_low_free(c); return orbis_error(e); }
    *out = c; ++conds; return 0;
}
static int32_t ensure_cond(GuestCond **cond) {
    if (!cond) return orbis_error(EINVAL);
    if (__atomic_load_n((uintptr_t *)cond, __ATOMIC_ACQUIRE) >= 2) return 0;
    pthread_mutex_lock(&static_init);
    int32_t e = 0;
    if ((uintptr_t)*cond < 2) {
        GuestCond *c = NULL;
        e = cond_init(&c, NULL, NULL);
        if (!e) __atomic_store_n(cond, c, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&static_init);
    return e;
}
static void cond_free(GuestCond *c) {
    pthread_cond_destroy(&c->native);
    pthread_mutex_destroy(&c->gate);
    runtime_low_free(c);
}
static ABI int32_t cond_destroy(GuestCond **cond) {
    if (!cond) return orbis_error(EINVAL);
    if ((uintptr_t)*cond < 2) return 0;
    GuestCond *c = *cond;
    pthread_mutex_lock(&c->gate);
    if (c->waiters > c->released) { pthread_mutex_unlock(&c->gate); return orbis_error(EBUSY); }
    const int leaving = c->waiters != 0;
    c->deleted = 1;
    pthread_mutex_unlock(&c->gate);
    if (!leaving) cond_free(c);
    *cond = NULL;
    return 0;
}
/* Releases the guest mutex, waits for a wakeup (until `end` when given) and takes the mutex again.
 * Host errno: ETIMEDOUT at `end`, the unlock's error (EPERM: not the owner) before any wait. */
static int wait_woken(GuestCond *c, GuestMutex *m, const struct timespec *end) {
    pthread_mutex_lock(&c->gate);
    c->waited = 1;
    if (c->kept) { c->kept = 0; pthread_mutex_unlock(&c->gate); return 0; }
    const int e = pthread_mutex_unlock(&m->native);
    if (e) { pthread_mutex_unlock(&c->gate); return e; }
    const unsigned mine = c->gen;
    ++c->waiters;
    int r = 0;
    for (;;) {
        if (c->released && c->gen != mine) { --c->released; r = 0; break; }
        if (r == ETIMEDOUT) break;
        r = end ? pthread_cond_timedwait(&c->native, &c->gate, end) : pthread_cond_wait(&c->native, &c->gate);
        if (r && r != ETIMEDOUT) break;
    }
    --c->waiters;
    if (c->released > c->waiters) c->released = c->waiters; /* a released waiter timed out first */
    const int last = c->deleted && !c->waiters;
    pthread_mutex_unlock(&c->gate);
    if (last) cond_free(c);
    const int relock = pthread_mutex_lock(&m->native);
    return relock ? relock : r;
}
/* Releases one blocked waiter (signal) or all of them (broadcast); kept when none waits and none
 * has waited yet. */
static int32_t wake(GuestCond **cond, int all) {
    int32_t e = ensure_cond(cond);
    if (e) return e;
    GuestCond *c = *cond;
    TRACE_SYNC(all ? "cond bcast" : "cond signal", c, NULL, 0);
    pthread_mutex_lock(&c->gate);
    if (!c->waiters) c->kept = !c->waited;
    else if (c->waiters > c->released) {
        c->released = all ? c->waiters : c->released + 1;
        ++c->gen;
        e = orbis_error(pthread_cond_broadcast(&c->native));
    }
    pthread_mutex_unlock(&c->gate);
    ++wakeups;
    return e;
}
static ABI int32_t cond_wait(GuestCond **cond, GuestMutex **mutex) {
    int32_t e = ensure_cond(cond);
    if (e) return e;
    if (!mutex || (uintptr_t)*mutex < 3) return orbis_error(EINVAL);
    ++waits;
    TRACE_SYNC("cond wait", *cond, *mutex, 0);
    const uint64_t wait_start = runtime_wait_begin();
    GuestCond *c = *cond;
    const int r = wait_woken(c, *mutex, NULL);
    TRACE_SYNC("cond woke", c, *mutex, r);
    runtime_wait_end("cond wait", wait_start, "cond", (long long)(uintptr_t)c);
    return orbis_error(r);
}
static int32_t cond_wait_until(GuestCond **cond, GuestMutex **mutex, const struct timespec *end) {
    int32_t e = ensure_cond(cond);
    if (e) return e;
    if (!mutex || (uintptr_t)*mutex < 3 || !end) return orbis_error(EINVAL);
    ++waits;
    TRACE_SYNC("cond twait", *cond, *mutex, 0);
    GuestCond *c = *cond;
    const int32_t r = timed_error(wait_woken(c, *mutex, end));
    TRACE_SYNC("cond twoke", c, *mutex, r);
    return r;
}
static ABI int32_t cond_timedwait(GuestCond **cond, GuestMutex **mutex, uint32_t usec) {
    struct timespec end;
    if (deadline_after(&end, usec)) return orbis_error(EINVAL);
    return cond_wait_until(cond, mutex, &end);
}
static ABI int32_t cond_signal(GuestCond **cond) { return wake(cond, 0); }
static ABI int32_t cond_broadcast(GuestCond **cond) { return wake(cond, 1); }
/* PS4 struct timespec is {int64 sec, int64 nsec}, identical to Linux x86-64. */
typedef struct { int64_t sec, nsec; } GuestTimespec;
static ABI int32_t cond_abs_timedwait(GuestCond **cond, GuestMutex **mutex, const GuestTimespec *abs) {
    if (!abs || abs->nsec < 0 || abs->nsec >= 1000000000) return orbis_error(EINVAL);
    struct timespec end = {.tv_sec = (time_t)abs->sec, .tv_nsec = (long)abs->nsec};
    return cond_wait_until(cond, mutex, &end);
}
/* POSIX pthread APIs return positive guest errno values, unlike scePthread. */
static int32_t posix_result(int32_t result) { return result ? (int32_t)((uint32_t)result & 0xffff) : 0; }
static ABI int32_t posix_attr_init(GuestAttr **out) { return posix_result(attr_init(out)); }
static ABI int32_t posix_attr_type(GuestAttr **attr,int type) { return posix_result(attr_type(attr,type)); }
static ABI int32_t posix_attr_destroy(GuestAttr **attr) { return posix_result(attr_destroy(attr)); }
static ABI int32_t posix_attr_protocol(GuestAttr **attr,int protocol) { return posix_result(attr_protocol(attr,protocol)); }
static ABI int32_t posix_mutex_init(GuestMutex **out,GuestAttr **attr) { return posix_result(mutex_init(out,attr,NULL)); }
static ABI int32_t posix_mutex_destroy(GuestMutex **m) { return posix_result(mutex_destroy(m)); }
static ABI int32_t posix_mutex_lock(GuestMutex **m) { return posix_result(mutex_lock(m)); }
static ABI int32_t posix_mutex_trylock(GuestMutex **m) { return posix_result(mutex_trylock(m)); }
static ABI int32_t posix_mutex_unlock(GuestMutex **m) { return posix_result(mutex_unlock(m)); }
static ABI int32_t posix_cond_init(GuestCond **c, void **a) { return posix_result(cond_init(c, a, NULL)); }
static ABI int32_t posix_cond_destroy(GuestCond **c) { return posix_result(cond_destroy(c)); }
static ABI int32_t posix_cond_wait(GuestCond **c, GuestMutex **m) { return posix_result(cond_wait(c, m)); }
static ABI int32_t posix_cond_timedwait(GuestCond **c, GuestMutex **m, const GuestTimespec *t) { return posix_result(cond_abs_timedwait(c, m, t)); }
static ABI int32_t posix_cond_signal(GuestCond **c) { return posix_result(cond_signal(c)); }
static ABI int32_t posix_cond_broadcast(GuestCond **c) { return posix_result(cond_broadcast(c)); }
static ABI int32_t condattr_init(void **attr) {
    if (!attr) return (int32_t)0x80020016; /* EINVAL */
    *attr=calloc(1,16);
    return *attr ? 0 : (int32_t)0x8002000C; /* ENOMEM */
}
static ABI int32_t condattr_destroy(void **attr) {
    if (!attr || !*attr) return (int32_t)0x80020016;
    free(*attr); *attr=NULL; return 0;
}
uintptr_t runtime_mutex_resolve(const char *name) {
    if (!strcmp(name,"m5-2bsNfv7s#libkernel")) return (uintptr_t)condattr_init;
    if (!strcmp(name,"waPcxYiR3WA#libkernel")) return (uintptr_t)condattr_destroy;
    if (!strcmp(name,"0TyVk4MSLt0#libkernel")) return (uintptr_t)posix_cond_init;
    if (!strcmp(name,"RXXqi4CtF8w#libkernel")) return (uintptr_t)posix_cond_destroy;
    if (!strcmp(name,"Op8TBGY5KHg#libkernel")) return (uintptr_t)posix_cond_wait;
    if (!strcmp(name,"27bAgiJmOh0#libkernel")) return (uintptr_t)posix_cond_timedwait;
    if (!strcmp(name,"2MOy+rUfuhQ#libkernel")) return (uintptr_t)posix_cond_signal;
    if (!strcmp(name,"mkx2fVhNMsg#libkernel")) return (uintptr_t)posix_cond_broadcast;
    if (!strcmp(name,"2Tb92quprl0#libkernel")) return (uintptr_t)cond_init;
    if (!strcmp(name,"g+PZd2hiacg#libkernel")) return (uintptr_t)cond_destroy;
    if (!strcmp(name,"WKAXJ4XBPQ4#libkernel")) return (uintptr_t)cond_wait;
    if (!strcmp(name,"BmMjYxmew1w#libkernel")) return (uintptr_t)cond_timedwait;
    if (!strcmp(name,"kDh-NfxgMtE#libkernel")) return (uintptr_t)cond_signal;
    if (!strcmp(name,"JGgj7Uvrl+A#libkernel")) return (uintptr_t)cond_broadcast;
    if (!strcmp(name,"IafI2PxcPnQ#libkernel")) return (uintptr_t)mutex_timedlock;
    if (!strcmp(name,"dQHWEsJtoE4#libkernel")) return (uintptr_t)posix_attr_init;
    if (!strcmp(name,"mDmgMOGVUqg#libkernel")) return (uintptr_t)posix_attr_type;
    if (!strcmp(name,"HF7lK46xzjY#libkernel")) return (uintptr_t)posix_attr_destroy;
    if (!strcmp(name,"5txKfcMUAok#libkernel")) return (uintptr_t)posix_attr_protocol;
    if (!strcmp(name,"ttHNfU+qDBU#libkernel")) return (uintptr_t)posix_mutex_init;
    if (!strcmp(name,"ltCfaGr2JGE#libkernel")) return (uintptr_t)posix_mutex_destroy;
    if (!strcmp(name,"7H0iTOciTLo#libkernel")) return (uintptr_t)posix_mutex_lock;
    if (!strcmp(name,"K-jXhbt2gn4#libkernel")) return (uintptr_t)posix_mutex_trylock;
    if (!strcmp(name,"2Z+PpY6CaJg#libkernel")) return (uintptr_t)posix_mutex_unlock;
    if (!strcmp(name, "F8bUHwAG284#libkernel")) return (uintptr_t)attr_init;
    if (!strcmp(name, "iMp8QpE+XO4#libkernel")) return (uintptr_t)attr_type;
    if (!strcmp(name, "smWEktiyyG0#libkernel")) return (uintptr_t)attr_destroy;
    if (!strcmp(name, "1FGvU0i9saQ#libkernel")) return (uintptr_t)attr_protocol;
    if (!strcmp(name, "cmo1RIYva9o#libkernel")) return (uintptr_t)mutex_init;
    if (!strcmp(name, "9UK1vLZQft4#libkernel")) return (uintptr_t)mutex_lock;
    if (!strcmp(name, "upoVrzMHFeE#libkernel")) return (uintptr_t)mutex_trylock;
    if (!strcmp(name, "tn3VlD0hG60#libkernel")) return (uintptr_t)mutex_unlock;
    if (!strcmp(name, "2Of0f+3mhhE#libkernel")) return (uintptr_t)mutex_destroy;
    return 0;
}
void runtime_mutex_report(void) {
    printf("Runtime: mutexes created=%zu, locks=%zu, unlocks=%zu\n", created, locks, unlocks);
    printf("Runtime: condition variables created=%zu, waits=%zu, wakeups=%zu\n", conds, waits, wakeups);
}

