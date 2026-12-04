#ifndef HACKJUKE_HTTP_H
#define HACKJUKE_HTTP_H

#include "util.h"
#include <pthread.h>
#include <signal.h>
#include <stddef.h>

#define HTTP_MAX_HEADER_SIZE  (16u * 1024u)
#define HTTP_MAX_BODY_SIZE    (64u * 1024u)
#define HTTP_QUEUE_CAP        64
#define HTTP_MAX_THREADS      64
#define HTTP_READ_TIMEOUT_MS  5000
#define HTTP_WRITE_TIMEOUT_MS 10000
#define HTTP_POLL_STEP_MS     200

typedef struct {
    char method[16];
    char path[1024];
    char query[2048];
    char content_type[128];
    char peer_ip[64];
    char x_forwarded_for[512];
    char x_real_ip[128];
    char host[256];
    char origin[256];
    char sec_fetch_site[32];
    char x_requested_with[64];
    int has_xff;
    int xff_invalid;
    int has_x_real_ip;
    int x_real_ip_invalid;
    int has_host;
    int host_invalid;
    int has_origin;
    int origin_invalid;
    int has_sec_fetch_site;
    int sec_fetch_site_invalid;
    int has_x_requested_with;
    char *body;
    size_t body_len;
} http_req_t;

typedef struct {
    int status;
    const char *content_type;
    int no_cache;
    strbuf_t body;
    const void *static_body;
    size_t static_len;
} http_res_t;

typedef void (*http_handler_fn)(const http_req_t *req, http_res_t *res, void *user_ctx);

typedef struct {
    int listen_fd;
    int num_threads;
    pthread_t threads[HTTP_MAX_THREADS];
    int queue[HTTP_QUEUE_CAP];
    size_t q_head;
    size_t q_tail;
    size_t q_count;
    int shutdown;
    pthread_mutex_t mu;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
    http_handler_fn handler;
    void *user_ctx;
    volatile sig_atomic_t *running;
} http_server_t;

/* Initialize and start listening on `bind_host:bind_port`. Returns 0 or -1. */
int http_server_init(http_server_t *srv, const char *bind_host, const char *bind_port,
                     int num_threads, http_handler_fn handler, void *user_ctx,
                     volatile sig_atomic_t *running);

/* Run the accept loop until `*running == 0`, then cleanly shut down and join workers. */
int http_server_run(http_server_t *srv);

/* Clean up server resources (closing listen socket if still open). */
void http_server_destroy(http_server_t *srv);

/* Helpers to populate responses. */
void http_res_init(http_res_t *res);
void http_res_free(http_res_t *res);
void http_res_set_static(http_res_t *res, int status, const char *content_type,
                         const void *data, size_t len);
void http_res_set_json(http_res_t *res, int status, const char *json);

#endif
