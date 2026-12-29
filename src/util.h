#ifndef UTIL_H
#define UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

uint64_t now_ms(void);
void make_http_date(time_t t, char *buf, size_t cap);
int str_ieq(const char *a, const char *b);
int strn_ieq(const char *a, const char *b, size_t n);
char *xstrdup(const char *s);

/* Returns 0 on success. -2 means the file is larger than max_bytes. */
int read_file(const char *path, unsigned char **out, size_t *len, size_t max_bytes);

#endif
