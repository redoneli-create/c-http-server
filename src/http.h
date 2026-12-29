#ifndef HTTP_H
#define HTTP_H

#include <stddef.h>

#define HTTP_MAX_HEADER 8192
#define HTTP_MAX_LINE 4096
#define HTTP_MAX_METHOD 8
#define HTTP_MAX_TARGET 2048
#define HTTP_MAX_PATH 2048

typedef struct {
    char method[HTTP_MAX_METHOD];
    char target[HTTP_MAX_TARGET];
    char path[HTTP_MAX_PATH];
    int version_major;
    int version_minor;
    int keep_alive;
    int has_body;
} http_request;

typedef enum {
    HTTP_PARSE_INCOMPLETE = 0,
    HTTP_PARSE_OK = 1,
    HTTP_PARSE_BAD = -1
} http_parse_result;

http_parse_result http_parse(const char *buf, size_t len, http_request *req,
                             size_t *consumed, int *status);
const char *http_status_text(int status);
int http_mime_type(const char *path, char *out, size_t cap);
int http_build_headers(char *out, size_t cap, int status, const char *content_type,
                       size_t content_length, const char *last_modified,
                       int keep_alive, const char *extra);

#endif
