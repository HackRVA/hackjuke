#define _POSIX_C_SOURCE 200809L
#include "api.h"
#include "http.h"
#include "mpd.h"
#include "util.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;

static void handle_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static void print_usage(const char *prog) {
    printf("Usage: %s [options]\n"
           "  -b <host>     HTTP bind address (default: 0.0.0.0)\n"
           "  -p <port>     HTTP port (default: 8080)\n"
           "  -H <host>     MPD host or Unix socket path (default: 127.0.0.1 or $MPD_HOST)\n"
           "  -P <port>     MPD port (default: 6600 or $MPD_PORT)\n"
           "  -a <pass>     MPD password\n"
           "  -t <threads>  Worker thread count 1..64 (default: 8)\n"
           "  -h            Show this help message\n",
           prog);
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    char bind_host[256] = "0.0.0.0";
    char bind_port[32] = "8080";
    char mpd_host[256] = "127.0.0.1";
    char mpd_port[32] = "6600";
    char mpd_pass[128] = "";
    int threads = 8;

    const char *env_host = getenv("MPD_HOST");
    if (env_host && *env_host) {
        const char *at = strchr(env_host, '@');
        if (at && at != env_host && *(at + 1) != '\0') {
            size_t plen = (size_t)(at - env_host);
            if (plen >= sizeof(mpd_pass)) plen = sizeof(mpd_pass) - 1;
            memcpy(mpd_pass, env_host, plen);
            mpd_pass[plen] = '\0';
            snprintf(mpd_host, sizeof(mpd_host), "%s", at + 1);
        } else {
            snprintf(mpd_host, sizeof(mpd_host), "%s", env_host);
        }
    }

    const char *env_port = getenv("MPD_PORT");
    if (env_port && *env_port) {
        snprintf(mpd_port, sizeof(mpd_port), "%s", env_port);
    }

    int opt;
    while ((opt = getopt(argc, argv, "b:p:H:P:a:t:h")) != -1) {
        switch (opt) {
        case 'b':
            snprintf(bind_host, sizeof(bind_host), "%s", optarg);
            break;
        case 'p':
            snprintf(bind_port, sizeof(bind_port), "%s", optarg);
            break;
        case 'H':
            snprintf(mpd_host, sizeof(mpd_host), "%s", optarg);
            break;
        case 'P':
            snprintf(mpd_port, sizeof(mpd_port), "%s", optarg);
            break;
        case 'a':
            snprintf(mpd_pass, sizeof(mpd_pass), "%s", optarg);
            break;
        case 't': {
            int val = 0;
            if (parse_int(optarg, &val) != 0 || val < 1 || val > HTTP_MAX_THREADS) {
                fprintf(stderr, "Invalid thread count '%s' (must be 1..%d)\n",
                        optarg, HTTP_MAX_THREADS);
                return 1;
            }
            threads = val;
            break;
        }
        case 'h':
            print_usage(argv[0]);
            return 0;
        default:
            print_usage(argv[0]);
            return 1;
        }
    }

    mpd_client_t mpd;
    if (mpd_client_init(&mpd, mpd_host, mpd_port, mpd_pass) != 0) {
        fprintf(stderr, "Failed to initialize MPD client\n");
        return 1;
    }

    http_server_t srv;
    if (http_server_init(&srv, bind_host, bind_port, threads,
                         api_handle_request, &mpd, &g_running) != 0) {
        mpd_client_destroy(&mpd);
        return 1;
    }

    if (mpd_host[0] == '/') {
        printf("hackjuke listening on http://%s:%s (MPD: unix:%s, workers: %d)\n",
               bind_host, bind_port, mpd_host, threads);
    } else {
        printf("hackjuke listening on http://%s:%s (MPD: %s:%s, workers: %d)\n",
               bind_host, bind_port, mpd_host, mpd_port, threads);
    }
    fflush(stdout);

    int rc = http_server_run(&srv);

    printf("\nhackjuke shutting down cleanly\n");
    http_server_destroy(&srv);
    mpd_client_destroy(&mpd);
    return rc == 0 ? 0 : 1;
}
