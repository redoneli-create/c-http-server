#include "http.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *find_crlf(const char *p, const char *end) {
    for (; p + 1 < end; p++) {
        if (p[0] == '\r' && p[1] == '\n') return p;
    }
    return NULL;
}

static size_t find_header_end(const char *buf, size_t len) {
    for (size_t i = 0; i + 3 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            return i;
        }
    }
    return (size_t)-1;
}

static int contains_ci_len(const char *hay, size_t hay_len, const char *needle) {
    size_t n = strlen(needle);
    if (n == 0 || hay_len < n) return 0;
    for (size_t i = 0; i + n <= hay_len; i++) {
        if (strn_ieq(hay + i, needle, n)) return 1;
    }
    return 0;
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Turn the request target into a path relative to the document root.
   Percent-decoding happens first, so /%2e%2e/ is treated like /../. */
static int decode_path(const char *target, char *out, size_t cap, int *status) {
    if (!target || target[0] != '/') {
        *status = 400;
        return -1;
    }

    const char *q = strchr(target, '?');
    size_t tlen = q ? (size_t)(q - target) : strlen(target);
    if (tlen >= HTTP_MAX_TARGET) {
        *status = 414;
        return -1;
    }

    char decoded[HTTP_MAX_TARGET];
    size_t dlen = 0;
    for (size_t i = 0; i < tlen; i++) {
        unsigned char c = (unsigned char)target[i];
        if (c == '%') {
            if (i + 2 >= tlen) {
                *status = 400;
                return -1;
            }
            int hi = hex_value(target[i + 1]);
            int lo = hex_value(target[i + 2]);
            if (hi < 0 || lo < 0) {
                *status = 400;
                return -1;
            }
            c = (unsigned char)((hi << 4) | lo);
            i += 2;
        }
        if (c == 0) {
            *status = 400;
            return -1;
        }
        decoded[dlen++] = (char)c;
    }
    decoded[dlen] = '\0';

    size_t out_len = 0;
    size_t i = 0;
    while (i < dlen) {
        while (i < dlen && decoded[i] == '/') i++;
        size_t start = i;
        while (i < dlen && decoded[i] != '/') i++;
        size_t seg_len = i - start;
        if (seg_len == 0) break;

        if (seg_len == 1 && decoded[start] == '.') continue;
        if (seg_len == 2 && decoded[start] == '.' && decoded[start + 1] == '.') {
            *status = 403;
            return -1;
        }
        if (memchr(decoded + start, '\\', seg_len) ||
            memchr(decoded + start, ':', seg_len)) {
            *status = 403;
            return -1;
        }
        if (out_len + 1 + seg_len >= cap) {
            *status = 414;
            return -1;
        }
        out[out_len++] = '/';
        memcpy(out + out_len, decoded + start, seg_len);
        out_len += seg_len;
    }

    if (out_len == 0) {
        out[0] = '/';
        out[1] = '\0';
        *status = 0;
        return 0;
    }
    if (dlen > 0 && decoded[dlen - 1] == '/' && out[out_len - 1] != '/') {
        if (out_len + 1 >= cap) {
            *status = 414;
            return -1;
        }
        out[out_len++] = '/';
    }
    out[out_len] = '\0';
    *status = 0;
    return 0;
}

http_parse_result http_parse(const char *buf, size_t len, http_request *req,
                             size_t *consumed, int *status) {
    memset(req, 0, sizeof(*req));
    size_t header_end = find_header_end(buf, len);
    if (header_end == (size_t)-1) {
        if (len >= HTTP_MAX_HEADER) {
            *status = 431;
            return HTTP_PARSE_BAD;
        }
        return HTTP_PARSE_INCOMPLETE;
    }

    /* header_end points at the last header's CRLF; include it when scanning lines */
    const char *end = buf + header_end + 2;
    const char *line_end = find_crlf(buf, end);
    if (!line_end) {
        *status = 400;
        return HTTP_PARSE_BAD;
    }
    if ((size_t)(line_end - buf) >= HTTP_MAX_LINE) {
        *status = 414;
        return HTTP_PARSE_BAD;
    }

    const char *sp1 = memchr(buf, ' ', (size_t)(line_end - buf));
    if (!sp1) {
        *status = 400;
        return HTTP_PARSE_BAD;
    }
    const char *sp2 = memchr(sp1 + 1, ' ', (size_t)(line_end - (sp1 + 1)));
    if (!sp2) {
        *status = 400;
        return HTTP_PARSE_BAD;
    }

    size_t mlen = (size_t)(sp1 - buf);
    size_t tlen = (size_t)(sp2 - (sp1 + 1));
    size_t vlen = (size_t)(line_end - (sp2 + 1));
    if (mlen == 0 || mlen >= sizeof(req->method)) {
        *status = 400;
        return HTTP_PARSE_BAD;
    }
    if (tlen == 0 || tlen >= sizeof(req->target)) {
        *status = 414;
        return HTTP_PARSE_BAD;
    }
    if (vlen != 8 || memcmp(sp2 + 1, "HTTP/1.0", 8) != 0) {
        if (vlen != 8 || memcmp(sp2 + 1, "HTTP/1.1", 8) != 0) {
            *status = 505;
            return HTTP_PARSE_BAD;
        }
    }

    memcpy(req->method, buf, mlen);
    req->method[mlen] = '\0';
    memcpy(req->target, sp1 + 1, tlen);
    req->target[tlen] = '\0';
    req->version_major = 1;
    req->version_minor = sp2[8] == '1' ? 1 : 0;
    req->keep_alive = req->version_minor == 1 ? 1 : 0;

    const char *p = line_end + 2;
    while (p < end) {
        const char *eol = find_crlf(p, end);
        if (!eol) {
            *status = 400;
            return HTTP_PARSE_BAD;
        }
        const char *colon = memchr(p, ':', (size_t)(eol - p));
        if (!colon) {
            *status = 400;
            return HTTP_PARSE_BAD;
        }

        const char *name = p;
        size_t name_len = (size_t)(colon - p);
        while (name_len > 0 && isspace((unsigned char)name[name_len - 1])) name_len--;

        const char *v = colon + 1;
        const char *ve = eol;
        while (v < ve && isspace((unsigned char)*v)) v++;
        while (ve > v && isspace((unsigned char)ve[-1])) ve--;

        if (name_len == 10 && strn_ieq(name, "Connection", 10)) {
            if (contains_ci_len(v, (size_t)(ve - v), "close")) {
                req->keep_alive = 0;
            } else if (contains_ci_len(v, (size_t)(ve - v), "keep-alive")) {
                req->keep_alive = 1;
            }
        } else if (name_len == 14 && strn_ieq(name, "Content-Length", 14)) {
            char tmp[64];
            size_t vl = (size_t)(ve - v);
            if (vl == 0 || vl >= sizeof(tmp)) {
                *status = 400;
                return HTTP_PARSE_BAD;
            }
            memcpy(tmp, v, vl);
            tmp[vl] = '\0';
            char *endp = NULL;
            errno = 0;
            unsigned long val = strtoul(tmp, &endp, 10);
            if (errno == ERANGE || endp == tmp || (endp && *endp != '\0')) {
                *status = 400;
                return HTTP_PARSE_BAD;
            }
            if (val > 0) req->has_body = 1;
        } else if (name_len == 17 && strn_ieq(name, "Transfer-Encoding", 17)) {
            req->has_body = 1;
        }
        p = eol + 2;
    }

    int path_status = 0;
    if (decode_path(req->target, req->path, sizeof(req->path), &path_status) != 0) {
        *status = path_status;
        return HTTP_PARSE_BAD;
    }

    *consumed = header_end + 4;
    *status = 200;
    return HTTP_PARSE_OK;
}

const char *http_status_text(int status) {
    switch (status) {
        case 200: return "OK";
        case 301: return "Moved Permanently";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 414: return "URI Too Long";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 505: return "HTTP Version Not Supported";
        default: return "Error";
    }
}

int http_build_headers(char *out, size_t cap, int status, const char *content_type,
                       size_t content_length, const char *last_modified,
                       int keep_alive, const char *extra) {
    char date[64];
    make_http_date(time(NULL), date, sizeof(date));
    char lm_line[128];
    lm_line[0] = '\0';
    if (last_modified) {
        snprintf(lm_line, sizeof(lm_line), "Last-Modified: %s\r\n", last_modified);
    }

    int n = snprintf(out, cap,
                     "HTTP/1.1 %d %s\r\n"
                     "Date: %s\r\n"
                     "Server: mini-http/1.0\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "%s%s"
                     "Connection: %s\r\n"
                     "\r\n",
                     status, http_status_text(status),
                     date,
                     content_type ? content_type : "application/octet-stream",
                     content_length,
                     lm_line,
                     extra ? extra : "",
                     keep_alive ? "keep-alive" : "close");
    if (n < 0 || (size_t)n >= cap) return -1;
    return n;
}

int http_mime_type(const char *path, char *out, size_t cap) {
    static const struct {
        const char *ext;
        const char *type;
    } types[] = {
        {"html", "text/html; charset=utf-8"},
        {"htm", "text/html; charset=utf-8"},
        {"css", "text/css; charset=utf-8"},
        {"js", "application/javascript; charset=utf-8"},
        {"mjs", "application/javascript; charset=utf-8"},
        {"json", "application/json; charset=utf-8"},
        {"txt", "text/plain; charset=utf-8"},
        {"md", "text/markdown; charset=utf-8"},
        {"xml", "application/xml; charset=utf-8"},
        {"png", "image/png"},
        {"jpg", "image/jpeg"},
        {"jpeg", "image/jpeg"},
        {"gif", "image/gif"},
        {"svg", "image/svg+xml"},
        {"webp", "image/webp"},
        {"ico", "image/x-icon"},
        {"pdf", "application/pdf"},
        {"wasm", "application/wasm"},
        {"mp4", "video/mp4"},
        {"mp3", "audio/mpeg"},
        {"wav", "audio/wav"},
        {"woff", "font/woff"},
        {"woff2", "font/woff2"},
        {"ttf", "font/ttf"},
        {"otf", "font/otf"},
        {"zip", "application/zip"},
        {"gz", "application/gzip"},
    };

    const char *dot = strrchr(path, '.');
    if (dot) {
        for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
            if (str_ieq(dot + 1, types[i].ext)) {
                snprintf(out, cap, "%s", types[i].type);
                return 0;
            }
        }
    }
    snprintf(out, cap, "application/octet-stream");
    return 0;
}
