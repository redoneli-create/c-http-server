#include "net.h"
#include "server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(const char *prog) {
    printf("usage: %s [-p port] [-d root] [-c]\n", prog);
    printf("  -p port   listen port, default 8080\n");
    printf("  -d root   document root, default www\n");
    printf("  -c        disable the file cache\n");
}

int main(int argc, char **argv) {
    int port = 8080;
    const char *root = "www";
    int cache_enabled = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            root = argv[++i];
        } else if (strcmp(argv[i], "-c") == 0) {
            cache_enabled = 0;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    if (port <= 0 || port > 65535) {
        fprintf(stderr, "invalid port: %d\n", port);
        return 1;
    }
    if (net_init() != 0) return 1;

    int rc = server_run(port, root, cache_enabled);
    net_cleanup();
    return rc;
}
