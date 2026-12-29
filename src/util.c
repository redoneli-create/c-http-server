#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#endif

uint64_t now_ms(void) {
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
#endif
}

void make_http_date(time_t t, char *buf, size_t cap) {
    struct tm *gmt = gmtime(&t);
    if (!gmt) {
        if (cap) buf[0] = '\0';
        return;
    }
    if (strftime(buf, cap, "%a, %d %b %Y %H:%M:%S GMT", gmt) == 0 && cap) {
        buf[0] = '\0';
    }
}

int strn_ieq(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 'a' - 'A');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 'a' - 'A');
        if (ca != cb) return 0;
        if (ca == '\0') return 1;
    }
    return 1;
}

int str_ieq(const char *a, const char *b) {
    size_t la = strlen(a);
    size_t lb = strlen(b);
    return la == lb && strn_ieq(a, b, la);
}

char *xstrdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

int read_file(const char *path, unsigned char **out, size_t *len, size_t max_bytes) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return -1;
    }
    long size = ftell(fp);
    if (size < 0) {
        fclose(fp);
        return -1;
    }
    if ((unsigned long)size > max_bytes) {
        fclose(fp);
        return -2;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return -1;
    }

    unsigned char *buf = (unsigned char *)malloc(size > 0 ? (size_t)size : 1);
    if (!buf) {
        fclose(fp);
        return -1;
    }
    if (size > 0 && fread(buf, 1, (size_t)size, fp) != (size_t)size) {
        free(buf);
        fclose(fp);
        return -1;
    }
    fclose(fp);
    *out = buf;
    *len = (size_t)size;
    return 0;
}
