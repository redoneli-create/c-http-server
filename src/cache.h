#ifndef CACHE_H
#define CACHE_H

#include <stddef.h>

typedef struct cache cache_t;

cache_t *cache_create(size_t max_bytes, size_t max_entry);
void cache_destroy(cache_t *c);

/* Returns 1 on hit (out is a malloc'ed copy), 0 on miss, -1 on allocation failure. */
int cache_get(cache_t *c, const char *key, unsigned char **out, size_t *len);

/* Returns 1 if stored, 0 if skipped because it is too large or allocation failed. */
int cache_put(cache_t *c, const char *key, const unsigned char *data, size_t len);

void cache_stats(const cache_t *c, size_t *entries, size_t *bytes,
                 unsigned long *hits, unsigned long *misses);

#endif
