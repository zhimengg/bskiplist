/*
 * test_api.c - checks the public operations of bskiplist.h against a simple
 * reference model. It knows nothing about nodes, so it applies to every variant.
 *
 * Part 1, one thread: random inserts, updates, deletes, gets and scans. Every
 * result must match the model.
 *
 * Part 2, many threads: thread t owns the key slots with slot % threads == t, so
 * threads share nodes but not keys, and each knows the exact state of its own
 * keys. At the end, one scan must match all the models together.
 *
 * A scan of n keys must return the n smallest keys from the start key, once each.
 * Any order is accepted if the variant sets SCAN_UNSORTED = 1.
 *
 * Usage: test_api [threads, default 8] [seed, default 1]
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <inttypes.h>
#include <pthread.h>

#include "bskiplist.h"

#define SINGLE_OPS  400000
#define THREAD_OPS  200000
#define DRAIN_EVERY 100000

/* Slot i is key 1 + i * stride: a wide stride also covers very large keys. */
typedef struct {
    size_t     slots;
    bsl_key_t  stride;
    uint8_t   *present;
    bsl_val_t *val;
} model_t;

typedef struct { bsl_key_t key; bsl_val_t val; } pair_t;

typedef struct {
    bsl_key_t *keys;
    bsl_val_t *vals;
    pair_t    *pairs;
    size_t     capacity;
    size_t     delivered;   /* set by the batch callback */
} scan_buf_t;

static uint64_t seed_arg = 1;

#define FAIL(...) do {                                                     \
        fprintf(stderr, "FAIL %s:%d (seed %" PRIu64 "): ",                 \
                __FILE__, __LINE__, seed_arg);                             \
        fprintf(stderr, __VA_ARGS__);                                      \
        fprintf(stderr, "\n");                                             \
        exit(1);                                                           \
    } while (0)

/* splitmix64 */
static uint64_t
rnd(uint64_t *s)
{
    uint64_t z = (*s += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static void *
xcalloc(size_t n, size_t size)
{
    void *p = calloc(n, size);
    if (!p) { perror("calloc"); exit(1); }
    return p;
}

static bsl_key_t key_of(const model_t *m, size_t slot) { return 1 + (bsl_key_t)slot * m->stride; }

/* First slot whose key is >= key (m->slots if there is none). */
static size_t
slot_from(const model_t *m, bsl_key_t key)
{
    if (key <= 1) return 0;
    size_t slot = (size_t)((key - 2) / m->stride) + 1;
    return slot < m->slots ? slot : m->slots;
}

static model_t
model_new(size_t slots, bsl_key_t stride)
{
    return (model_t){ slots, stride, xcalloc(slots, 1), xcalloc(slots, sizeof(bsl_val_t)) };
}

static void model_free(model_t *m) { free(m->present); free(m->val); }

static scan_buf_t
scan_buf_new(size_t capacity)
{
    return (scan_buf_t){ xcalloc(capacity, sizeof(bsl_key_t)), xcalloc(capacity, sizeof(bsl_val_t)),
                         xcalloc(capacity, sizeof(pair_t)), capacity, 0 };
}

static void scan_buf_free(scan_buf_t *b) { free(b->keys); free(b->vals); free(b->pairs); }

static int
compare_pair(const void *a, const void *b)
{
    bsl_key_t x = ((const pair_t *)a)->key, y = ((const pair_t *)b)->key;
    return (x > y) - (x < y);
}

/* A retry delivers a batch again, so each batch is stored at its offset. */
static void
batch_cb(bsl_range_t range, void *arg)
{
    scan_buf_t *b = arg;
    if (range.offset > b->capacity || range.count > b->capacity - range.offset)
        return;     /* the count returned by the scan is checked by the caller */
    memcpy(b->keys + range.offset, range.keys, range.count * sizeof(bsl_key_t));
    memcpy(b->vals + range.offset, range.vals, range.count * sizeof(bsl_val_t));
    b->delivered = range.offset + range.count;
}

/* Scans with one of the two entry points; leaves the pairs, sorted by key, in b->pairs. */
static size_t
scan(bsl_t *list, bsl_key_t start, size_t length, scan_buf_t *b, int use_batch)
{
    size_t n;
    if (use_batch)
    {
        b->delivered = 0;
        n = bsl_scan_n_batch(list, start, length, batch_cb, b);
        if (n != b->delivered)
            FAIL("bsl_scan_n_batch returned %zu but its last batch ended at %zu", n, b->delivered);
    }
    else
        n = bsl_scan_n(list, start, length, b->keys, b->vals, b->capacity);

    if (n > length)
        FAIL("scan of %zu keys returned %zu", length, n);

    for (size_t i = 0; i < n; i++)
    {
        b->pairs[i] = (pair_t){ b->keys[i], b->vals[i] };
#ifndef BSL_SCAN_UNSORTED
        if (i > 0 && b->keys[i] <= b->keys[i - 1])
            FAIL("scan from %" PRIu64 ": key %" PRIu64 " after key %" PRIu64
                 " (set SCAN_UNSORTED = 1 if any order is intended)",
                 start, b->keys[i], b->keys[i - 1]);
#endif
    }
#ifdef BSL_SCAN_UNSORTED
    qsort(b->pairs, n, sizeof(pair_t), compare_pair);
#else
    (void)compare_pair;
#endif
    return n;
}

/* The scan must return exactly the first `length` keys of the model from start. */
static void
expect_scan(bsl_t *list, const model_t *m, bsl_key_t start, size_t length, scan_buf_t *b, int use_batch)
{
    size_t n = scan(list, start, length, b, use_batch);
    size_t i = 0;
    for (size_t s = slot_from(m, start); s < m->slots && i < length; s++)
    {
        if (!m->present[s]) continue;
        if (i == n)
            FAIL("scan of %zu keys from %" PRIu64 " stopped after %zu; next key is %" PRIu64,
                 length, start, n, key_of(m, s));
        if (b->pairs[i].key != key_of(m, s) || b->pairs[i].val != m->val[s])
            FAIL("scan from %" PRIu64 ", result %zu: got %" PRIu64 "=%" PRIu64 ", expected %" PRIu64 "=%" PRIu64,
                 start, i, b->pairs[i].key, b->pairs[i].val, key_of(m, s), m->val[s]);
        i++;
    }
    if (i != n)
        FAIL("scan of %zu keys from %" PRIu64 " returned %zu, expected %zu", length, start, n, i);
}

/* Insert, update, delete or get of one slot, compared with the model. */
static void
point_op(bsl_t *list, model_t *m, size_t slot, uint64_t *seed)
{
    bsl_key_t key = key_of(m, slot);
    unsigned  op  = rnd(seed) % 100;

    if (op < 45)
    {
        bsl_val_t val = rnd(seed);
        int ret = bsl_insert(list, key, val);
        if (ret != 1) FAIL("insert(%" PRIu64 ") returned %d, expected 1", key, ret);
        m->present[slot] = 1;
        m->val[slot]     = val;
    }
    else if (op < 70)
    {
        int ret = bsl_delete(list, key);
        if (ret != m->present[slot])
            FAIL("delete(%" PRIu64 ") returned %d, expected %d", key, ret, m->present[slot]);
        m->present[slot] = 0;
    }

    /* Always read the key again: a completed write must be visible at once. */
    bsl_val_t val = 0;
    int ret = bsl_get(list, key, &val);
    if (ret != m->present[slot])
        FAIL("get(%" PRIu64 ") returned %d, expected %d", key, ret, m->present[slot]);
    if (ret && val != m->val[slot])
        FAIL("get(%" PRIu64 ") gave value %" PRIu64 ", expected %" PRIu64, key, val, m->val[slot]);
}

/* A start key at, just before or just after a slot. */
static bsl_key_t
random_start(const model_t *m, uint64_t *seed)
{
    return key_of(m, rnd(seed) % m->slots) - 1 + rnd(seed) % 3;
}

static void
test_edge_keys(void)
{
    bsl_t     *list = bsl_new();
    bsl_val_t  val;
    scan_buf_t b = scan_buf_new(4);
    model_t    empty = model_new(1, 1);

    expect_scan(list, &empty, 0, 4, &b, 0);
    expect_scan(list, &empty, 1, 4, &b, 1);
    if (bsl_get(list, 5, &val) != 0)    FAIL("get on an empty list found a key");
    if (bsl_delete(list, 5) != 0)       FAIL("delete on an empty list removed a key");

    /* The two reserved keys are refused. */
    const bsl_key_t reserved[] = { BSL_KEY_MIN, BSL_KEY_MAX };
    for (int i = 0; i < 2; i++)
    {
        if (bsl_insert(list, reserved[i], 7) != 0)   FAIL("insert of reserved key %" PRIu64 " accepted", reserved[i]);
        if (bsl_get(list, reserved[i], &val) != 0)   FAIL("get found reserved key %" PRIu64, reserved[i]);
        if (bsl_delete(list, reserved[i]) != 0)      FAIL("delete removed reserved key %" PRIu64, reserved[i]);
    }

    /* The smallest and the largest usable key, and a buffer smaller than the request. */
    if (bsl_insert(list, 1, 11) != 1)                FAIL("insert of the smallest key");
    if (bsl_insert(list, BSL_KEY_MAX - 1, 22) != 1)  FAIL("insert of the largest key");
    if (scan(list, 0, 4, &b, 0) != 2 || b.pairs[0].val != 11 || b.pairs[1].val != 22)
        FAIL("scan of the smallest and the largest key");
    if (scan(list, 2, 4, &b, 1) != 1 || b.pairs[0].key != BSL_KEY_MAX - 1)
        FAIL("scan up to the largest key");
    if (scan(list, 0, 0, &b, 0) != 0)                FAIL("scan of zero keys returned keys");
    if (bsl_scan_n(list, 0, 4, b.keys, b.vals, 1) != 1 || b.keys[0] != 1)
        FAIL("scan must stop at the capacity of the buffer");

    model_free(&empty);
    scan_buf_free(&b);
    bsl_destroy(list);
}

static void
test_single(size_t slots, bsl_key_t stride, uint64_t seed)
{
    printf("  one thread: %zu keys, stride %" PRIu64 "\n", slots, stride);
    bsl_t     *list = bsl_new();
    model_t    m    = model_new(slots, stride);
    scan_buf_t b    = scan_buf_new(slots + 1);

    for (int i = 1; i <= SINGLE_OPS; i++)
    {
        point_op(list, &m, rnd(&seed) % slots, &seed);
        if (i % 16 == 0)
            expect_scan(list, &m, random_start(&m, &seed), 1 + rnd(&seed) % 300 % slots, &b, i % 32 == 0);
        if (i % 20000 == 0)
            expect_scan(list, &m, 0, slots + 1, &b, i % 40000 == 0);

        /* Remove everything now and then: empty nodes, then growth again. */
        if (i % DRAIN_EVERY == 0)
        {
            for (size_t s = 0; s < slots; s++)
            {
                int ret = bsl_delete(list, key_of(&m, s));
                if (ret != m.present[s])
                    FAIL("drain: delete(%" PRIu64 ") returned %d, expected %d", key_of(&m, s), ret, m.present[s]);
                m.present[s] = 0;
            }
            expect_scan(list, &m, 0, slots + 1, &b, 0);
        }
    }
    scan_buf_free(&b);
    model_free(&m);
    bsl_destroy(list);
}

typedef struct {
    bsl_t             *list;
    model_t           *m;       /* shared; a thread touches only its own slots */
    size_t             tid, threads;
    uint64_t           seed;
    pthread_barrier_t *start;
} worker_t;

/* Other threads change their keys during the scan, so only the caller's own keys are exact. */
static void
expect_own_keys(const worker_t *w, bsl_key_t start, size_t length, scan_buf_t *b, int use_batch)
{
    const model_t *m = w->m;
    size_t n = scan(w->list, start, length, b, use_batch);
    size_t s = slot_from(m, start);
    while (s < m->slots && s % w->threads != w->tid) s++;

    for (size_t i = 0; i < n; i++)
    {
        bsl_key_t key = b->pairs[i].key;
        if (key < start)                           FAIL("scan from %" PRIu64 " returned smaller key %" PRIu64, start, key);
        if (i > 0 && key == b->pairs[i - 1].key)   FAIL("scan returned key %" PRIu64 " twice", key);
        if ((key - 1) % m->stride != 0 || (key - 1) / m->stride >= m->slots)
            FAIL("scan returned key %" PRIu64 ", which was never inserted", key);

        size_t slot = (size_t)((key - 1) / m->stride);
        for (; s < slot; s += w->threads)
            if (m->present[s]) FAIL("scan from %" PRIu64 " missed key %" PRIu64, start, key_of(m, s));
        if (slot % w->threads == w->tid)
        {
            if (!m->present[slot])                 FAIL("scan returned deleted key %" PRIu64, key);
            if (b->pairs[i].val != m->val[slot])   FAIL("scan returned an old value of key %" PRIu64, key);
            s += w->threads;
        }
    }
    if (n < length)     /* the scan says that it reached the end */
        for (; s < m->slots; s += w->threads)
            if (m->present[s]) FAIL("scan from %" PRIu64 " missed key %" PRIu64 " at the end", start, key_of(m, s));
}

static void *
worker_main(void *arg)
{
    worker_t  *w   = arg;
    size_t     own = (w->m->slots - w->tid + w->threads - 1) / w->threads;
    scan_buf_t b   = scan_buf_new(300);

    pthread_barrier_wait(w->start);
    for (int i = 1; i <= THREAD_OPS; i++)
    {
        point_op(w->list, w->m, w->tid + (rnd(&w->seed) % own) * w->threads, &w->seed);
        if (i % 16 == 0)
            expect_own_keys(w, random_start(w->m, &w->seed), 1 + rnd(&w->seed) % 300, &b, i % 32 == 0);
    }
    scan_buf_free(&b);
    return NULL;
}

static void
test_threads(size_t slots, bsl_key_t stride, size_t threads, uint64_t seed)
{
    printf("  %zu threads: %zu keys, stride %" PRIu64 "\n", threads, slots, stride);
    bsl_t            *list = bsl_new();
    model_t           m    = model_new(slots, stride);
    pthread_t        *th   = xcalloc(threads, sizeof *th);
    worker_t         *w    = xcalloc(threads, sizeof *w);
    pthread_barrier_t start;
    pthread_barrier_init(&start, NULL, (unsigned)threads);

    for (size_t t = 0; t < threads; t++)
    {
        w[t] = (worker_t){ list, &m, t, threads, rnd(&seed), &start };
        if (pthread_create(&th[t], NULL, worker_main, &w[t]) != 0) FAIL("pthread_create");
    }
    for (size_t t = 0; t < threads; t++)
        pthread_join(th[t], NULL);

    scan_buf_t b = scan_buf_new(slots + 1);
    expect_scan(list, &m, 0, slots + 1, &b, 0);
    expect_scan(list, &m, 0, slots + 1, &b, 1);

    scan_buf_free(&b);
    pthread_barrier_destroy(&start);
    free(w);
    free(th);
    model_free(&m);
    bsl_destroy(list);
}

int
main(int argc, char **argv)
{
    int threads = argc > 1 ? atoi(argv[1]) : 8;
    if (argc > 2) seed_arg = strtoull(argv[2], NULL, 10);
    if (threads < 1 || threads > 200)
    {
        fprintf(stderr, "Usage: test_api [threads 1-200] [seed]\n");
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("test_api: seed %" PRIu64 "\n", seed_arg);

    /* Dense keys, and keys spread over the full 64-bit range. */
    const size_t few = 500, many = 50000;
    test_edge_keys();
    test_single(few,  1, seed_arg);
    test_single(many, 1, seed_arg + 1);
    test_single(many, (BSL_KEY_MAX - 2) / many, seed_arg + 2);
    test_threads(few,  1, (size_t)threads, seed_arg + 3);
    test_threads(many, 1, (size_t)threads, seed_arg + 4);
    test_threads(many, (BSL_KEY_MAX - 2) / many, (size_t)threads, seed_arg + 5);

    printf("test_api: PASS\n");
    return 0;
}
