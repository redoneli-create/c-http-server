#include "cache.h"
#include "util.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct entry {
    char *key;
    unsigned char *data;
    size_t len;
    uint64_t hash;
    struct entry *hnext;
    struct entry *prev;
    struct entry *next;
} entry_t;

struct cache {
    entry_t **buckets;
    size_t bucket_count;
    entry_t *head;
    entry_t *tail;
    size_t max_bytes;
    size_t max_entry;
    size_t used_bytes;
    size_t count;
    unsigned long hits;
    unsigned long misses;
};

static uint64_t fnv1a(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ULL;
    }
    return h;
}

static entry_t *find_entry(cache_t *c, const char *key, uint64_t hash) {
    size_t idx = (size_t)(hash % c->bucket_count);
    for (entry_t *e = c->buckets[idx]; e; e = e->hnext) {
        if (e->hash == hash && strcmp(e->key, key) == 0) return e;
    }
    return NULL;
}

static void lru_remove(cache_t *c, entry_t *e) {
    if (e->prev) e->prev->next = e->next;
    else c->head = e->next;
    if (e->next) e->next->prev = e->prev;
    else c->tail = e->prev;
}

static void lru_push_front(cache_t *c, entry_t *e) {
    e->prev = NULL;
    e->next = c->head;
    if (c->head) c->head->prev = e;
    c->head = e;
    if (!c->tail) c->tail = e;
}

static void lru_move_front(cache_t *c, entry_t *e) {
    if (c->head == e) return;
    lru_remove(c, e);
    lru_push_front(c, e);
}

static void entry_free(entry_t *e) {
    if (!e) return;
    free(e->key);
    free(e->data);
    free(e);
}

static void evict_tail(cache_t *c) {
    entry_t *e = c->tail;
    if (!e) return;

    size_t idx = (size_t)(e->hash % c->bucket_count);
    entry_t **pp = &c->buckets[idx];
    while (*pp && *pp != e) pp = &(*pp)->hnext;
    if (*pp == e) *pp = e->hnext;

    lru_remove(c, e);
    c->used_bytes -= e->len;
    c->count--;
    entry_free(e);
}

cache_t *cache_create(size_t max_bytes, size_t max_entry) {
    cache_t *c = (cache_t *)calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->bucket_count = 64;
    c->buckets = (entry_t **)calloc(c->bucket_count, sizeof(entry_t *));
    if (!c->buckets) {
        free(c);
        return NULL;
    }
    c->max_bytes = max_bytes;
    c->max_entry = max_entry;
    return c;
}

void cache_destroy(cache_t *c) {
    if (!c) return;
    entry_t *e = c->head;
    while (e) {
        entry_t *next = e->next;
        entry_free(e);
        e = next;
    }
    free(c->buckets);
    free(c);
}

int cache_get(cache_t *c, const char *key, unsigned char **out, size_t *len) {
    if (!c || !key) return 0;
    uint64_t h = fnv1a(key);
    entry_t *e = find_entry(c, key, h);
    if (!e) {
        c->misses++;
        return 0;
    }
    unsigned char *copy = (unsigned char *)malloc(e->len ? e->len : 1);
    if (!copy) return -1;
    if (e->len) memcpy(copy, e->data, e->len);
    lru_move_front(c, e);
    c->hits++;
    *out = copy;
    *len = e->len;
    return 1;
}

int cache_put(cache_t *c, const char *key, const unsigned char *data, size_t len) {
    if (!c || !key) return 0;
    if (len > c->max_entry || len > c->max_bytes) return 0;

    uint64_t h = fnv1a(key);
    entry_t *e = find_entry(c, key, h);
    if (e) {
        unsigned char *copy = (unsigned char *)malloc(len ? len : 1);
        if (!copy) return 0;
        if (len) memcpy(copy, data, len);
        c->used_bytes -= e->len;
        free(e->data);
        e->data = copy;
        e->len = len;
        c->used_bytes += len;
        lru_move_front(c, e);
        return 1;
    }

    while (c->used_bytes + len > c->max_bytes && c->tail) {
        evict_tail(c);
    }
    if (c->used_bytes + len > c->max_bytes) return 0;

    e = (entry_t *)calloc(1, sizeof(*e));
    if (!e) return 0;
    e->key = xstrdup(key);
    e->data = (unsigned char *)malloc(len ? len : 1);
    if (!e->key || !e->data) {
        entry_free(e);
        return 0;
    }
    if (len) memcpy(e->data, data, len);
    e->len = len;
    e->hash = h;

    size_t idx = (size_t)(h % c->bucket_count);
    e->hnext = c->buckets[idx];
    c->buckets[idx] = e;
    lru_push_front(c, e);
    c->used_bytes += len;
    c->count++;
    return 1;
}

void cache_stats(const cache_t *c, size_t *entries, size_t *bytes,
                 unsigned long *hits, unsigned long *misses) {
    if (!c) {
        if (entries) *entries = 0;
        if (bytes) *bytes = 0;
        if (hits) *hits = 0;
        if (misses) *misses = 0;
        return;
    }
    if (entries) *entries = c->count;
    if (bytes) *bytes = c->used_bytes;
    if (hits) *hits = c->hits;
    if (misses) *misses = c->misses;
}
