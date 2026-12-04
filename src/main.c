#define _POSIX_C_SOURCE 200809L
#include "api.h"
#include "http.h"
#include "mpd.h"
#include "net.h"
#include "util.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define THEME_MAX_BYTES (256u * 1024u)

static volatile sig_atomic_t g_running = 1;

static void handle_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static int load_theme_file(const char *path, char **out_buf, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "Failed to open theme file '%s': %s\n", path, strerror(errno));
        return -1;
    }

    strbuf_t sb;
    sb_init(&sb);

    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0) {
        if (sb.len + n > THEME_MAX_BYTES) {
            fprintf(stderr, "Theme file '%s' exceeds maximum size of %u bytes\n",
                    path, THEME_MAX_BYTES);
            sb_free(&sb);
            fclose(fp);
            return -1;
        }
        if (sb_append_len(&sb, chunk, n) != 0) {
            fprintf(stderr, "Out of memory reading theme file '%s'\n", path);
            sb_free(&sb);
            fclose(fp);
            return -1;
        }
    }

    if (ferror(fp)) {
        fprintf(stderr, "Error reading theme file '%s': %s\n", path, strerror(errno));
        sb_free(&sb);
        fclose(fp);
        return -1;
    }
    fclose(fp);

    if (!sb.data) {
        if (sb_reserve(&sb, 0) != 0) {
            fprintf(stderr, "Out of memory allocating empty theme buffer\n");
            return -1;
        }
    }

    *out_buf = sb.data;
    *out_len = sb.len;
    return 0;
}

static void print_usage(const char *prog) {
    printf("Usage: %s [options]\n"
           "  -b <host>     HTTP bind address (default: 0.0.0.0)\n"
           "  -p <port>     HTTP port (default: 8080)\n"
           "  -H <host>     MPD host or Unix socket path (default: 127.0.0.1 or $MPD_HOST)\n"
           "  -P <port>     MPD port (default: 6600 or $MPD_PORT)\n"
           "  -a <pass>     MPD password\n"
           "  -c <file>     Custom CSS theme file served at /theme.css\n"
           "  -L <cidr>     Allow control only from CIDR (repeatable; enables Spectator Mode)\n"
           "  -X <cidr>     Trust X-Forwarded-For / X-Real-IP from proxy CIDR (repeatable)\n"
           "  -A <host>     Allow only matching Host headers (repeatable; DNS rebinding guard)\n"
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
    char theme_path[512] = "";
    net_cidr_list_t allow_control = {0};
    net_cidr_list_t trusted_proxies = {0};
    net_host_list_t allow_hosts = {0};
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
    while ((opt = getopt(argc, argv, "b:p:H:P:a:c:L:X:A:t:h")) != -1) {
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
        case 'c':
            snprintf(theme_path, sizeof(theme_path), "%s", optarg);
            break;
        case 'L':
            if (net_cidr_list_add(&allow_control, optarg) != 0) {
                fprintf(stderr, "Invalid control CIDR '%s'\n", optarg);
                return 1;
            }
            break;
        case 'X':
            if (net_cidr_list_add(&trusted_proxies, optarg) != 0) {
                fprintf(stderr, "Invalid trusted proxy CIDR '%s'\n", optarg);
                return 1;
            }
            break;
        case 'A':
            if (net_host_list_add(&allow_hosts, optarg) != 0) {
                fprintf(stderr, "Invalid allowed host '%s'\n", optarg);
                return 1;
            }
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

    char *theme_css = NULL;
    size_t theme_css_len = 0;
    if (theme_path[0] != '\0') {
        if (load_theme_file(theme_path, &theme_css, &theme_css_len) != 0) {
            return 1;
        }
    }

    mpd_client_t mpd;
    if (mpd_client_init(&mpd, mpd_host, mpd_port, mpd_pass) != 0) {
        fprintf(stderr, "Failed to initialize MPD client\n");
        free(theme_css);
        return 1;
    }

    api_ctx_t api_ctx = {
        .mpd = &mpd,
        .theme_css = theme_css,
        .theme_css_len = theme_css_len,
        .allow_control = allow_control,
        .trusted_proxies = trusted_proxies,
        .allow_hosts = allow_hosts,
    };

    http_server_t srv;
    if (http_server_init(&srv, bind_host, bind_port, threads,
                         api_handle_request, &api_ctx, &g_running) != 0) {
        mpd_client_destroy(&mpd);
        free(theme_css);
        return 1;
    }

    if (mpd_host[0] == '/') {
        printf("hackjuke listening on http://%s:%s (MPD: unix:%s, workers: %d)\n",
               bind_host, bind_port, mpd_host, threads);
    } else {
        printf("hackjuke listening on http://%s:%s (MPD: %s:%s, workers: %d)\n",
               bind_host, bind_port, mpd_host, mpd_port, threads);
    }
    if (allow_control.count > 0) {
        printf("Spectator mode active (control CIDRs: %zu, trusted proxies: %zu)\n",
               allow_control.count, trusted_proxies.count);
    }
    if (allow_hosts.count > 0) {
        printf("Allowed Host headers: %zu\n", allow_hosts.count);
    }
    fflush(stdout);

    int rc = http_server_run(&srv);

    printf("\nhackjuke shutting down cleanly\n");
    http_server_destroy(&srv);
    mpd_client_destroy(&mpd);
    free(theme_css);
    return rc == 0 ? 0 : 1;
}
