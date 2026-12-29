#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "server.h"
#include "cache.h"
#include "http.h"
#include "net.h"
#include "util.h"

#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifndef _WIN32
#include <sys/select.h>
#include <sys/time.h>
#endif

#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#endif

#define PATH_MAX_LEN 1024
#define INBUF_SIZE HTTP_MAX_HEADER
#define MAX_CONNS 256
#define MAX_CACHE_ENTRY (256u * 1024u)
#define CACHE_MAX_BYTES (16u * 1024u * 1024u)
#define IDLE_TIMEOUT_MS 30000u
#define FILE_BUF_SIZE 16384
#define HEADER_BUF 4096

typedef struct {
    socket_t fd;
    char peer[64];
    int state;
    char inbuf[INBUF_SIZE];
    size_t in_len;
    char *out;
    size_t out_len;
    size_t out_sent;
    FILE *fp;
    size_t file_left;
    char file_buf[FILE_BUF_SIZE];
    size_t file_buf_len;
    size_t file_buf_sent;
    int keep_alive;
    int close_after;
    int head_only;
    uint64_t last_active;
} conn_t;

enum { ST_READING = 0, ST_WRITING = 1 };

static conn_t g_conns[MAX_CONNS];
static char g_root[PATH_MAX_LEN];
static cache_t *g_cache;
static uint64_t g_start_ms;
static unsigned long g_requests;
static int g_active;
static volatile sig_atomic_t g_running = 1;

static void close_conn(conn_t *c);
static void finish_response(conn_t *c);
static void process_conn_input(conn_t *c);
static void handle_request(conn_t *c, const http_request *req);

static void handle_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static void log_request(const conn_t *c, const http_request *req, int status) {
    printf("%s - \"%s %s HTTP/%d.%d\" %d\n",
           c->peer, req->method, req->target,
           req->version_major, req->version_minor, status);
    fflush(stdout);
}

static int queue_headers(conn_t *c, int status, const char *ctype,
                         size_t content_length, const char *lm, const char *extra) {
    char header[HEADER_BUF];
    int len = http_build_headers(header, sizeof header, status, ctype,
                                 content_length, lm,
                                 c->keep_alive && !c->close_after, extra);
    if (len < 0) return -1;
    char *out = (char *)malloc((size_t)len);
    if (!out) return -1;
    memcpy(out, header, (size_t)len);

    free(c->out);
    c->out = out;
    c->out_len = (size_t)len;
    c->out_sent = 0;
    c->fp = NULL;
    c->file_left = 0;
    c->file_buf_len = 0;
    c->file_buf_sent = 0;
    c->state = ST_WRITING;
    return 0;
}

static int queue_response(conn_t *c, int status, const char *ctype,
                          const void *body, size_t body_len,
                          const char *lm, const char *extra) {
    char header[HEADER_BUF];
    int len = http_build_headers(header, sizeof header, status, ctype,
                                 body_len, lm,
                                 c->keep_alive && !c->close_after, extra);
    if (len < 0) return -1;
    size_t total = (size_t)len + (c->head_only ? 0 : body_len);
    char *out = (char *)malloc(total ? total : 1);
    if (!out) return -1;
    memcpy(out, header, (size_t)len);
    if (!c->head_only && body_len && body) {
        memcpy(out + len, body, body_len);
    }

    free(c->out);
    c->out = out;
    c->out_len = total;
    c->out_sent = 0;
    c->fp = NULL;
    c->file_left = 0;
    c->file_buf_len = 0;
    c->file_buf_sent = 0;
    c->state = ST_WRITING;
    return 0;
}

static void send_error(conn_t *c, int status, const char *msg, const char *extra) {
    char body[512];
    const char *text = http_status_text(status);
    int len = snprintf(body, sizeof body,
                       "<!doctype html><html><head><meta charset=\"utf-8\">"
                       "<title>%d %s</title></head><body><h1>%d %s</h1><p>%s</p>"
                       "</body></html>\n",
                       status, text, status, text, msg);
    if (len < 0) len = 0;
    if ((size_t)len >= sizeof body) len = (int)sizeof body - 1;
    if (queue_response(c, status, "text/html; charset=utf-8",
                       body, (size_t)len, NULL, extra) != 0) {
        c->close_after = 1;
        close_conn(c);
    }
}

static void send_redirect(conn_t *c, const char *target) {
    const char *q = strchr(target, '?');
    size_t n = q ? (size_t)(q - target) : strlen(target);
    char location[HTTP_MAX_TARGET + 2];
    if (n + 2 >= sizeof location) {
        send_error(c, 414, "URI too long.", NULL);
        return;
    }
    memcpy(location, target, n);
    if (n == 0 || location[n - 1] != '/') location[n++] = '/';
    location[n] = '\0';

    char extra[HTTP_MAX_TARGET + 32];
    int len = snprintf(extra, sizeof extra, "Location: %s\r\n", location);
    if (len < 0 || (size_t)len >= sizeof extra) {
        send_error(c, 414, "URI too long.", NULL);
        return;
    }
    send_error(c, 301, "Moved permanently.", extra);
}

static void send_stats(conn_t *c) {
    size_t entries = 0, bytes = 0;
    unsigned long hits = 0, misses = 0;
    cache_stats(g_cache, &entries, &bytes, &hits, &misses);
    unsigned long long uptime = (unsigned long long)((now_ms() - g_start_ms) / 1000);
    char body[512];
    int len = snprintf(body, sizeof body,
                       "{\"requests\":%lu,\"active\":%d,"
                       "\"cache_hits\":%lu,\"cache_misses\":%lu,"
                       "\"cache_entries\":%zu,\"cache_bytes\":%zu,"
                       "\"uptime_sec\":%llu}\n",
                       g_requests, g_active, hits, misses,
                       entries, bytes, uptime);
    if (len < 0 || (size_t)len >= sizeof body) {
        send_error(c, 500, "stats failed.", NULL);
        return;
    }
    if (queue_response(c, 200, "application/json; charset=utf-8",
                       body, (size_t)len, NULL, NULL) != 0) {
        c->close_after = 1;
        close_conn(c);
    }
}

/* resolve a URL path to a real path and make sure it stays under g_root */
static int resolve_path(const char *url_path, char *out, size_t cap, struct stat *st) {
    char candidate[PATH_MAX_LEN];
    int n = snprintf(candidate, sizeof candidate, "%s%s", g_root, url_path);
    if (n < 0 || (size_t)n >= sizeof candidate) return 414;

    char resolved[PATH_MAX_LEN];
#ifdef _WIN32
    if (!_fullpath(resolved, candidate, (int)sizeof resolved)) return 404;
#else
    if (!realpath(candidate, resolved)) return 404;
#endif

    size_t root_len = strlen(g_root);
#ifdef _WIN32
    int prefix_ok = _strnicmp(resolved, g_root, root_len) == 0;
#else
    int prefix_ok = strncmp(resolved, g_root, root_len) == 0;
#endif
    if (!prefix_ok) return 403;

    int filesystem_root = (strcmp(g_root, "/") == 0);
#ifdef _WIN32
    if (strlen(g_root) == 3 && g_root[1] == ':' &&
        (g_root[2] == '\\' || g_root[2] == '/')) filesystem_root = 1;
#endif
    if (!filesystem_root) {
        char next = resolved[root_len];
        if (next != '\0' && next != '/' && next != '\\') return 403;
    }

    if (strlen(resolved) + 1 > cap) return 414;
    strcpy(out, resolved);
    if (stat(out, st) != 0) return 404;
    return 200;
}

static int resolve_request(const char *url_path, char *out, size_t cap,
                           struct stat *st, int *redirect) {
    *redirect = 0;
    char path[PATH_MAX_LEN];
    int status = resolve_path(url_path, path, sizeof path, st);
    if (status != 200) return status;

    if (S_ISDIR(st->st_mode)) {
        size_t len = strlen(url_path);
        if (len == 0 || url_path[len - 1] != '/') {
            *redirect = 1;
            return 301;
        }
        char index_path[HTTP_MAX_PATH + 16];
        int n = snprintf(index_path, sizeof index_path, "%sindex.html", url_path);
        if (n < 0 || (size_t)n >= sizeof index_path) return 414;
        status = resolve_path(index_path, out, cap, st);
        if (status != 200) return 403;
        if (!S_ISREG(st->st_mode)) return 403;
        return 200;
    }
    if (!S_ISREG(st->st_mode)) return 403;
    if (strlen(path) + 1 > cap) return 414;
    strcpy(out, path);
    return 200;
}

static void send_file_response(conn_t *c, const char *path, const struct stat *st) {
    if (st->st_size < 0) {
        send_error(c, 500, "bad file size.", NULL);
        return;
    }
    size_t size = (size_t)st->st_size;
    char lm[64];
    make_http_date(st->st_mtime, lm, sizeof lm);
    char ctype[128];
    http_mime_type(path, ctype, sizeof ctype);

    if (c->head_only) {
        if (queue_headers(c, 200, ctype, size, lm, NULL) != 0) {
            c->close_after = 1;
            close_conn(c);
        }
        return;
    }

    if (size <= MAX_CACHE_ENTRY) {
        unsigned char *body = NULL;
        size_t body_len = 0;
        if (g_cache) {
            int hit = cache_get(g_cache, path, &body, &body_len);
            if (hit == 1) {
                int rc = queue_response(c, 200, ctype, body, body_len, lm, NULL);
                free(body);
                if (rc != 0) {
                    c->close_after = 1;
                    close_conn(c);
                }
                return;
            }
            if (hit < 0) {
                send_error(c, 500, "out of memory.", NULL);
                return;
            }
        }
        if (read_file(path, &body, &body_len, MAX_CACHE_ENTRY) != 0) {
            send_error(c, 500, "cannot read file.", NULL);
            return;
        }
        if (g_cache) cache_put(g_cache, path, body, body_len);
        int rc = queue_response(c, 200, ctype, body, body_len, lm, NULL);
        free(body);
        if (rc != 0) {
            c->close_after = 1;
            close_conn(c);
        }
        return;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        send_error(c, 500, "cannot open file.", NULL);
        return;
    }
    if (queue_headers(c, 200, ctype, size, lm, NULL) != 0) {
        fclose(fp);
        c->close_after = 1;
        close_conn(c);
        return;
    }
    c->fp = fp;
    c->file_left = size;
    c->file_buf_len = 0;
    c->file_buf_sent = 0;
}

static void handle_request(conn_t *c, const http_request *req) {
    g_requests++;
    c->keep_alive = req->keep_alive;
    c->head_only = strcmp(req->method, "HEAD") == 0;
    c->close_after = 0;

    if (strcmp(req->method, "GET") != 0 && strcmp(req->method, "HEAD") != 0) {
        c->close_after = 1;
        send_error(c, 405, "Only GET and HEAD are supported.", "Allow: GET, HEAD\r\n");
        log_request(c, req, 405);
        return;
    }
    if (req->has_body) {
        c->close_after = 1;
        send_error(c, 400, "Request body is not supported.", NULL);
        log_request(c, req, 400);
        return;
    }
    if (strcmp(req->path, "/stats") == 0) {
        send_stats(c);
        log_request(c, req, 200);
        return;
    }

    char path[PATH_MAX_LEN];
    struct stat st;
    int redirect = 0;
    int status = resolve_request(req->path, path, sizeof path, &st, &redirect);
    if (status == 301) {
        send_redirect(c, req->target);
        log_request(c, req, 301);
        return;
    }
    if (status != 200) {
        if (status == 403) {
            send_error(c, 403, "Directory listing is disabled or access is forbidden.", NULL);
        } else if (status == 404) {
            send_error(c, 404, "File not found.", NULL);
        } else if (status == 414) {
            send_error(c, 414, "URI too long.", NULL);
        } else {
            send_error(c, status, "Request failed.", NULL);
        }
        log_request(c, req, status);
        return;
    }
    send_file_response(c, path, &st);
    log_request(c, req, 200);
}

static void process_conn_input(conn_t *c) {
    while (c->state == ST_READING) {
        http_request req;
        size_t consumed = 0;
        int status = 0;
        http_parse_result r = http_parse(c->inbuf, c->in_len, &req, &consumed, &status);
        if (r == HTTP_PARSE_INCOMPLETE) return;
        if (r == HTTP_PARSE_BAD) {
            c->keep_alive = 0;
            c->close_after = 1;
            c->head_only = 0;
            send_error(c, status > 0 ? status : 400, "Bad request.", NULL);
            return;
        }
        if (consumed > c->in_len) consumed = c->in_len;
        if (consumed < c->in_len) {
            memmove(c->inbuf, c->inbuf + consumed, c->in_len - consumed);
        }
        c->in_len -= consumed;
        handle_request(c, &req);
        return;
    }
}

static void handle_read(conn_t *c) {
    for (;;) {
        if (c->in_len >= sizeof c->inbuf) {
            c->keep_alive = 0;
            c->close_after = 1;
            c->head_only = 0;
            send_error(c, 431, "Request header is too large.", NULL);
            return;
        }
        int n = (int)recv(c->fd, c->inbuf + c->in_len,
                          (int)(sizeof c->inbuf - c->in_len), 0);
        if (n > 0) {
            c->in_len += (size_t)n;
            c->last_active = now_ms();
            process_conn_input(c);
            if (c->fd == NET_INVALID_SOCKET || c->state != ST_READING) return;
        } else if (n == 0) {
            close_conn(c);
            return;
        } else {
            if (net_would_block()) return;
            if (net_interrupted()) continue;
            close_conn(c);
            return;
        }
    }
}

static int send_buf(conn_t *c, const char *buf, size_t *sent, size_t len) {
    while (*sent < len) {
        int n = (int)send(c->fd, buf + *sent, (int)(len - *sent), 0);
        if (n > 0) {
            *sent += (size_t)n;
        } else if (n == 0) {
            return -1;
        } else {
            if (net_would_block()) return 0;
            if (net_interrupted()) continue;
            return -1;
        }
    }
    return 1;
}

static void handle_write(conn_t *c) {
    if (c->out && c->out_sent < c->out_len) {
        int r = send_buf(c, c->out, &c->out_sent, c->out_len);
        if (r < 0) {
            close_conn(c);
            return;
        }
        if (r == 0) return;
    }
    if (c->out_sent < c->out_len) return;
    if (!c->fp) {
        finish_response(c);
        return;
    }

    for (;;) {
        if (c->file_buf_sent < c->file_buf_len) {
            int r = send_buf(c, c->file_buf, &c->file_buf_sent, c->file_buf_len);
            if (r < 0) {
                close_conn(c);
                return;
            }
            if (r == 0) return;
        }
        if (c->file_buf_sent >= c->file_buf_len) {
            if (c->file_left == 0) {
                finish_response(c);
                return;
            }
            size_t want = sizeof c->file_buf;
            if (want > c->file_left) want = c->file_left;
            size_t got = fread(c->file_buf, 1, want, c->fp);
            if (got == 0) {
                close_conn(c);
                return;
            }
            c->file_left -= got;
            c->file_buf_len = got;
            c->file_buf_sent = 0;
        }
    }
}

static void finish_response(conn_t *c) {
    int keep = c->keep_alive && !c->close_after;

    free(c->out);
    c->out = NULL;
    c->out_len = 0;
    c->out_sent = 0;
    if (c->fp) {
        fclose(c->fp);
        c->fp = NULL;
    }
    c->file_left = 0;
    c->file_buf_len = 0;
    c->file_buf_sent = 0;
    c->head_only = 0;
    c->close_after = 0;

    if (!keep) {
        close_conn(c);
        return;
    }
    c->state = ST_READING;
    c->keep_alive = 0;
    c->last_active = now_ms();
    process_conn_input(c);
}

static void close_conn(conn_t *c) {
    if (c->fd != NET_INVALID_SOCKET) {
        net_close(c->fd);
        c->fd = NET_INVALID_SOCKET;
        if (g_active > 0) g_active--;
    }
    free(c->out);
    c->out = NULL;
    if (c->fp) {
        fclose(c->fp);
        c->fp = NULL;
    }
    c->out_len = 0;
    c->out_sent = 0;
    c->file_left = 0;
    c->file_buf_len = 0;
    c->file_buf_sent = 0;
    c->in_len = 0;
    c->state = ST_READING;
    c->keep_alive = 0;
    c->close_after = 0;
    c->head_only = 0;
}

static void handle_accept(socket_t listen_fd) {
    for (;;) {
        char peer[64];
        socket_t fd = net_accept(listen_fd, peer, sizeof peer);
        if (fd == NET_INVALID_SOCKET) return;
        if ((uintptr_t)fd >= (uintptr_t)FD_SETSIZE) {
            net_close(fd);
            continue;
        }
        int slot = -1;
        for (int i = 0; i < MAX_CONNS; i++) {
            if (g_conns[i].fd == NET_INVALID_SOCKET) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            net_close(fd);
            continue;
        }
        conn_t *c = &g_conns[slot];
        memset(c, 0, sizeof(*c));
        c->fd = fd;
        c->state = ST_READING;
        c->last_active = now_ms();
        snprintf(c->peer, sizeof c->peer, "%s", peer);
        g_active++;
    }
}

static void sweep_idle(void) {
    uint64_t now = now_ms();
    for (int i = 0; i < MAX_CONNS; i++) {
        conn_t *c = &g_conns[i];
        if (c->fd == NET_INVALID_SOCKET) continue;
        if (now - c->last_active > IDLE_TIMEOUT_MS) close_conn(c);
    }
}

static int init_root(const char *root) {
#ifdef _WIN32
    if (!_fullpath(g_root, root, (int)sizeof g_root)) {
        fprintf(stderr, "bad root: %s\n", root);
        return -1;
    }
#else
    if (!realpath(root, g_root)) {
        fprintf(stderr, "bad root: %s\n", root);
        return -1;
    }
#endif
    size_t n = strlen(g_root);
    while (n > 1 && (g_root[n - 1] == '/' || g_root[n - 1] == '\\')) {
#ifdef _WIN32
        if (n == 3 && g_root[1] == ':') break;
#endif
        g_root[--n] = '\0';
    }

    struct stat st;
    if (stat(g_root, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "root is not a directory: %s\n", g_root);
        return -1;
    }
    return 0;
}

int server_run(int port, const char *root, int cache_enabled) {
    if (init_root(root) != 0) return 1;

    socket_t listen_fd = net_listen(port);
    if (listen_fd == NET_INVALID_SOCKET) return 1;

    if (cache_enabled) {
        g_cache = cache_create(CACHE_MAX_BYTES, MAX_CACHE_ENTRY);
        if (!g_cache) fprintf(stderr, "cache disabled: out of memory\n");
    }

    for (int i = 0; i < MAX_CONNS; i++) {
        memset(&g_conns[i], 0, sizeof(g_conns[i]));
        g_conns[i].fd = NET_INVALID_SOCKET;
        g_conns[i].state = ST_READING;
    }
    g_requests = 0;
    g_active = 0;
    g_start_ms = now_ms();
    g_running = 1;

    printf("serving %s on http://127.0.0.1:%d/\n", g_root, port);
    fflush(stdout);

    signal(SIGINT, handle_signal);
#ifdef SIGTERM
    signal(SIGTERM, handle_signal);
#endif
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif

    while (g_running) {
        fd_set rfds, wfds;
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        FD_SET(listen_fd, &rfds);
        int maxfd = (int)listen_fd;
        for (int i = 0; i < MAX_CONNS; i++) {
            conn_t *c = &g_conns[i];
            if (c->fd == NET_INVALID_SOCKET) continue;
            if (c->state == ST_READING) FD_SET(c->fd, &rfds);
            else FD_SET(c->fd, &wfds);
            if ((int)c->fd > maxfd) maxfd = (int)c->fd;
        }

        struct timeval tv;
        tv.tv_sec = 1;
        tv.tv_usec = 0;
#ifdef _WIN32
        int n = select(0, &rfds, &wfds, NULL, &tv);
#else
        int n = select(maxfd + 1, &rfds, &wfds, NULL, &tv);
#endif
        if (n < 0) {
            if (net_interrupted()) continue;
            fprintf(stderr, "select() failed\n");
            break;
        }
        if (n == 0) {
            sweep_idle();
            continue;
        }

        if (FD_ISSET(listen_fd, &rfds)) handle_accept(listen_fd);
        for (int i = 0; i < MAX_CONNS; i++) {
            conn_t *c = &g_conns[i];
            if (c->fd == NET_INVALID_SOCKET) continue;
            if (FD_ISSET(c->fd, &rfds)) handle_read(c);
            if (c->fd != NET_INVALID_SOCKET && FD_ISSET(c->fd, &wfds)) {
                handle_write(c);
            }
        }
        sweep_idle();
    }

    for (int i = 0; i < MAX_CONNS; i++) {
        if (g_conns[i].fd != NET_INVALID_SOCKET) close_conn(&g_conns[i]);
    }
    net_close(listen_fd);
    cache_destroy(g_cache);
    g_cache = NULL;
    return 0;
}
