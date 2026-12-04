#define _POSIX_C_SOURCE 200809L
#include "http.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

void http_res_init(http_res_t *res) {
    res->status = 200;
    res->content_type = "text/plain; charset=utf-8";
    res->no_cache = 0;
    sb_init(&res->body);
    res->static_body = NULL;
    res->static_len = 0;
}

void http_res_free(http_res_t *res) {
    sb_free(&res->body);
    res->static_body = NULL;
    res->static_len = 0;
}

void http_res_set_static(http_res_t *res, int status, const char *content_type,
                         const void *data, size_t len) {
    res->status = status;
    res->content_type = content_type;
    res->no_cache = 0;
    res->static_body = data;
    res->static_len = len;
}

void http_res_set_json(http_res_t *res, int status, const char *json) {
    res->status = status;
    res->content_type = "application/json; charset=utf-8";
    res->no_cache = 1;
    res->static_body = NULL;
    res->static_len = 0;
    sb_reset(&res->body);
    sb_append(&res->body, json ? json : "{}");
}

static const char *status_reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Payload Too Large";
    case 414: return "URI Too Long";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    default:  return "Error";
    }
}

static int send_all(int fd, const void *buf, size_t len) {
    const char *p = (const char *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static void send_simple_error(int fd, int status, const char *msg) {
    char body[256];
    int blen = snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}\n", msg);
    if (blen < 0) blen = 0;
    if ((size_t)blen >= sizeof(body)) blen = (int)(sizeof(body) - 1);

    char hdr[1024];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %d %s\r\n"
                        "Content-Type: application/json; charset=utf-8\r\n"
                        "Content-Length: %d\r\n"
                        "Connection: close\r\n"
                        "X-Content-Type-Options: nosniff\r\n"
                        "X-Frame-Options: DENY\r\n"
                        "Referrer-Policy: no-referrer\r\n"
                        "Content-Security-Policy: default-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'\r\n"
                        "Cache-Control: no-store\r\n\r\n",
                        status, status_reason(status), blen);
    if (hlen > 0 && (size_t)hlen < sizeof(hdr)) {
        if (send_all(fd, hdr, (size_t)hlen) == 0 && blen > 0) {
            send_all(fd, body, (size_t)blen);
        }
    }
}

static int read_request(int fd, http_req_t *req, int *err_status, const char **err_msg) {
    memset(req, 0, sizeof(*req));
    *err_status = 400;
    *err_msg = "malformed HTTP request";

    char *hdr_buf = malloc(HTTP_MAX_HEADER_SIZE + 1);
    if (!hdr_buf) {
        *err_status = 500;
        *err_msg = "out of memory";
        return -1;
    }

    size_t total = 0;
    const char *hdr_end = NULL;
    while (total < HTTP_MAX_HEADER_SIZE) {
        ssize_t n = recv(fd, hdr_buf + total, HTTP_MAX_HEADER_SIZE - total, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(hdr_buf);
            return -1;
        }
        if (n == 0) {
            free(hdr_buf);
            return -1;
        }
        total += (size_t)n;
        hdr_buf[total] = '\0';
        hdr_end = strstr(hdr_buf, "\r\n\r\n");
        if (hdr_end) {
            break;
        }
    }

    if (!hdr_end) {
        free(hdr_buf);
        *err_status = 400;
        *err_msg = "HTTP headers too large or incomplete";
        return -1;
    }

    size_t hdr_bytes = (size_t)(hdr_end - hdr_buf) + 4;
    size_t leftover = total - hdr_bytes;

    /* Parse request line */
    const char *line_end = strstr(hdr_buf, "\r\n");
    if (!line_end || line_end > hdr_end) {
        free(hdr_buf);
        return -1;
    }

    size_t req_line_len = (size_t)(line_end - hdr_buf);
    const char *sp1 = memchr(hdr_buf, ' ', req_line_len);
    if (!sp1) {
        free(hdr_buf);
        return -1;
    }
    size_t mlen = (size_t)(sp1 - hdr_buf);
    if (mlen == 0 || mlen >= sizeof(req->method)) {
        free(hdr_buf);
        return -1;
    }
    memcpy(req->method, hdr_buf, mlen);
    req->method[mlen] = '\0';

    const char *uri_start = sp1 + 1;
    size_t rem = req_line_len - mlen - 1;
    const char *sp2 = memchr(uri_start, ' ', rem);
    if (!sp2) {
        free(hdr_buf);
        return -1;
    }
    size_t uri_len = (size_t)(sp2 - uri_start);
    if (uri_len == 0) {
        free(hdr_buf);
        return -1;
    }

    const char *ver_start = sp2 + 1;
    size_t ver_len = (size_t)(line_end - ver_start);
    if (ver_len < 5 || strncmp(ver_start, "HTTP/", 5) != 0) {
        free(hdr_buf);
        return -1;
    }

    const char *qmark = memchr(uri_start, '?', uri_len);
    size_t path_len = qmark ? (size_t)(qmark - uri_start) : uri_len;
    if (path_len >= sizeof(req->path)) {
        free(hdr_buf);
        *err_status = 414;
        *err_msg = "request URI too long";
        return -1;
    }
    memcpy(req->path, uri_start, path_len);
    req->path[path_len] = '\0';

    if (qmark) {
        size_t qlen = uri_len - path_len - 1;
        if (qlen >= sizeof(req->query)) {
            free(hdr_buf);
            *err_status = 414;
            *err_msg = "query string too long";
            return -1;
        }
        memcpy(req->query, qmark + 1, qlen);
        req->query[qlen] = '\0';
    }

    /* Parse headers */
    long long content_length = 0;
    int has_content_length = 0;
    const char *cur = line_end + 2;
    while (cur < hdr_end) {
        const char *next = strstr(cur, "\r\n");
        if (!next || next == cur) break;

        size_t hlen = (size_t)(next - cur);
        const char *colon = memchr(cur, ':', hlen);
        if (colon) {
            size_t klen = (size_t)(colon - cur);
            const char *val = colon + 1;
            size_t vlen = hlen - klen - 1;
            while (vlen > 0 && (*val == ' ' || *val == '\t')) {
                val++;
                vlen--;
            }
            while (vlen > 0 && (val[vlen - 1] == ' ' || val[vlen - 1] == '\t')) {
                vlen--;
            }

            if (klen == 14 && strncasecmp(cur, "Content-Length", 14) == 0) {
                if (vlen == 0 || vlen > 20) {
                    free(hdr_buf);
                    return -1;
                }
                char cl_buf[32];
                memcpy(cl_buf, val, vlen);
                cl_buf[vlen] = '\0';
                for (size_t i = 0; i < vlen; i++) {
                    if (!isdigit((unsigned char)cl_buf[i])) {
                        free(hdr_buf);
                        return -1;
                    }
                }
                errno = 0;
                char *end = NULL;
                long long parsed = strtoll(cl_buf, &end, 10);
                if (errno != 0 || end == cl_buf || *end != '\0' || parsed < 0) {
                    free(hdr_buf);
                    return -1;
                }
                if (has_content_length && parsed != content_length) {
                    free(hdr_buf);
                    return -1;
                }
                content_length = parsed;
                has_content_length = 1;
            } else if (klen == 12 && strncasecmp(cur, "Content-Type", 12) == 0) {
                size_t copy = vlen < sizeof(req->content_type) - 1
                                  ? vlen
                                  : sizeof(req->content_type) - 1;
                memcpy(req->content_type, val, copy);
                req->content_type[copy] = '\0';
            } else if (klen == 15 && strncasecmp(cur, "X-Forwarded-For", 15) == 0) {
                req->has_xff = 1;
                if (!req->xff_invalid) {
                    if (vlen == 0) {
                        req->xff_invalid = 1;
                        req->x_forwarded_for[0] = '\0';
                    } else {
                        size_t cur_len = strlen(req->x_forwarded_for);
                        size_t sep = cur_len > 0 ? 2 : 0;
                        if (cur_len + sep + vlen < sizeof(req->x_forwarded_for)) {
                            if (sep > 0) {
                                memcpy(req->x_forwarded_for + cur_len, ", ", 2);
                                cur_len += 2;
                            }
                            memcpy(req->x_forwarded_for + cur_len, val, vlen);
                            req->x_forwarded_for[cur_len + vlen] = '\0';
                        } else {
                            req->xff_invalid = 1;
                            req->x_forwarded_for[0] = '\0';
                        }
                    }
                }
            } else if (klen == 9 && strncasecmp(cur, "X-Real-IP", 9) == 0) {
                if (req->has_x_real_ip) {
                    req->x_real_ip_invalid = 1;
                    req->x_real_ip[0] = '\0';
                }
                req->has_x_real_ip = 1;
                if (!req->x_real_ip_invalid) {
                    if (vlen > 0 && vlen < sizeof(req->x_real_ip)) {
                        memcpy(req->x_real_ip, val, vlen);
                        req->x_real_ip[vlen] = '\0';
                    } else {
                        req->x_real_ip_invalid = 1;
                        req->x_real_ip[0] = '\0';
                    }
                }
            } else if (klen == 4 && strncasecmp(cur, "Host", 4) == 0) {
                if (req->has_host || vlen == 0 || vlen >= sizeof(req->host)) {
                    req->host_invalid = 1;
                    req->host[0] = '\0';
                } else {
                    memcpy(req->host, val, vlen);
                    req->host[vlen] = '\0';
                }
                req->has_host = 1;
            } else if (klen == 6 && strncasecmp(cur, "Origin", 6) == 0) {
                if (req->has_origin || vlen == 0 || vlen >= sizeof(req->origin)) {
                    req->origin_invalid = 1;
                    req->origin[0] = '\0';
                } else {
                    memcpy(req->origin, val, vlen);
                    req->origin[vlen] = '\0';
                }
                req->has_origin = 1;
            } else if (klen == 14 && strncasecmp(cur, "Sec-Fetch-Site", 14) == 0) {
                if (req->has_sec_fetch_site || vlen == 0 || vlen >= sizeof(req->sec_fetch_site)) {
                    req->sec_fetch_site_invalid = 1;
                    req->sec_fetch_site[0] = '\0';
                } else {
                    memcpy(req->sec_fetch_site, val, vlen);
                    req->sec_fetch_site[vlen] = '\0';
                }
                req->has_sec_fetch_site = 1;
            } else if (klen == 16 && strncasecmp(cur, "X-Requested-With", 16) == 0) {
                if (vlen > 0) {
                    size_t copy = vlen < sizeof(req->x_requested_with) - 1
                                      ? vlen
                                      : sizeof(req->x_requested_with) - 1;
                    memcpy(req->x_requested_with, val, copy);
                    req->x_requested_with[copy] = '\0';
                    req->has_x_requested_with = 1;
                }
            }
        }
        cur = next + 2;
    }

    if (req->host_invalid) {
        free(hdr_buf);
        *err_status = 400;
        *err_msg = "invalid Host header";
        return -1;
    }

    if ((size_t)content_length > HTTP_MAX_BODY_SIZE) {
        free(hdr_buf);
        *err_status = 413;
        *err_msg = "request body too large";
        return -1;
    }

    req->body_len = (size_t)content_length;
    if (req->body_len > 0) {
        req->body = malloc(req->body_len + 1);
        if (!req->body) {
            free(hdr_buf);
            *err_status = 500;
            *err_msg = "out of memory";
            return -1;
        }
        size_t copied = leftover < req->body_len ? leftover : req->body_len;
        if (copied > 0) {
            memcpy(req->body, hdr_buf + hdr_bytes, copied);
        }
        while (copied < req->body_len) {
            ssize_t n = recv(fd, req->body + copied, req->body_len - copied, 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                free(req->body);
                req->body = NULL;
                free(hdr_buf);
                return -1;
            }
            if (n == 0) {
                free(req->body);
                req->body = NULL;
                free(hdr_buf);
                return -1;
            }
            copied += (size_t)n;
        }
        req->body[req->body_len] = '\0';
    }

    free(hdr_buf);
    return 0;
}

static void populate_peer_ip(int fd, http_req_t *req) {
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (getpeername(fd, (struct sockaddr *)&ss, &slen) != 0) {
        return;
    }
    if (ss.ss_family == AF_INET) {
        const struct sockaddr_in *s4 = (const struct sockaddr_in *)&ss;
        inet_ntop(AF_INET, &s4->sin_addr, req->peer_ip, sizeof(req->peer_ip));
    } else if (ss.ss_family == AF_INET6) {
        const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)&ss;
        inet_ntop(AF_INET6, &s6->sin6_addr, req->peer_ip, sizeof(req->peer_ip));
    }
}

static void handle_client(http_server_t *srv, int fd) {
    struct timeval tv;
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    http_req_t req;
    int err_status = 400;
    const char *err_msg = "bad request";
    if (read_request(fd, &req, &err_status, &err_msg) != 0) {
        send_simple_error(fd, err_status, err_msg);
        close(fd);
        return;
    }
    populate_peer_ip(fd, &req);

    http_res_t res;
    http_res_init(&res);
    srv->handler(&req, &res, srv->user_ctx);

    const void *payload = res.static_body ? res.static_body : (const void *)res.body.data;
    size_t payload_len = res.static_body ? res.static_len : res.body.len;
    if (!payload) {
        payload_len = 0;
    }

    char hdr[1024];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %d %s\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n"
                        "X-Content-Type-Options: nosniff\r\n"
                        "X-Frame-Options: DENY\r\n"
                        "Referrer-Policy: no-referrer\r\n"
                        "Content-Security-Policy: default-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'\r\n"
                        "%s\r\n",
                        res.status, status_reason(res.status),
                        res.content_type ? res.content_type : "application/octet-stream",
                        payload_len,
                        res.no_cache ? "Cache-Control: no-store\r\n" : "");

    if (hlen > 0 && (size_t)hlen < sizeof(hdr)) {
        if (send_all(fd, hdr, (size_t)hlen) == 0) {
            if (strcmp(req.method, "HEAD") != 0 && payload_len > 0) {
                send_all(fd, payload, payload_len);
            }
        }
    }

    http_res_free(&res);
    free(req.body);
    close(fd);
}

static void *worker_thread(void *arg) {
    http_server_t *srv = (http_server_t *)arg;
    for (;;) {
        pthread_mutex_lock(&srv->mu);
        while (srv->q_count == 0 && !srv->shutdown) {
            pthread_cond_wait(&srv->not_empty, &srv->mu);
        }
        if (srv->q_count == 0 && srv->shutdown) {
            pthread_mutex_unlock(&srv->mu);
            break;
        }
        int client_fd = srv->queue[srv->q_head];
        srv->q_head = (srv->q_head + 1) % HTTP_QUEUE_CAP;
        srv->q_count--;
        pthread_cond_signal(&srv->not_full);
        pthread_mutex_unlock(&srv->mu);

        handle_client(srv, client_fd);
    }
    return NULL;
}

int http_server_init(http_server_t *srv, const char *bind_host, const char *bind_port,
                     int num_threads, http_handler_fn handler, void *user_ctx,
                     volatile sig_atomic_t *running) {
    memset(srv, 0, sizeof(*srv));
    srv->listen_fd = -1;
    if (num_threads < 1) num_threads = 1;
    if (num_threads > HTTP_MAX_THREADS) num_threads = HTTP_MAX_THREADS;
    srv->num_threads = num_threads;
    srv->handler = handler;
    srv->user_ctx = user_ctx;
    srv->running = running;

    if (pthread_mutex_init(&srv->mu, NULL) != 0) return -1;
    if (pthread_cond_init(&srv->not_empty, NULL) != 0) {
        pthread_mutex_destroy(&srv->mu);
        return -1;
    }
    if (pthread_cond_init(&srv->not_full, NULL) != 0) {
        pthread_cond_destroy(&srv->not_empty);
        pthread_mutex_destroy(&srv->mu);
        return -1;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    const char *host_arg = (bind_host && *bind_host) ? bind_host : NULL;
    const char *port_arg = (bind_port && *bind_port) ? bind_port : "8080";
    struct addrinfo *res = NULL;
    int gai = getaddrinfo(host_arg, port_arg, &hints, &res);
    if (gai != 0) {
        fprintf(stderr, "http: getaddrinfo(%s:%s): %s\n",
                host_arg ? host_arg : "*", port_arg, gai_strerror(gai));
        http_server_destroy(srv);
        return -1;
    }

    int fd = -1;
    int last_errno = EADDRINUSE;
    for (struct addrinfo *rp = res; rp; rp = rp->ai_next) {
        int s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s < 0) {
            last_errno = errno;
            continue;
        }
        int yes = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (bind(s, rp->ai_addr, rp->ai_addrlen) == 0) {
            if (listen(s, 128) == 0) {
                fd = s;
                break;
            }
        }
        last_errno = errno;
        close(s);
    }
    freeaddrinfo(res);

    if (fd < 0) {
        fprintf(stderr, "http: failed to bind/listen on %s:%s: %s\n",
                host_arg ? host_arg : "*", port_arg, strerror(last_errno));
        http_server_destroy(srv);
        return -1;
    }

    srv->listen_fd = fd;
    return 0;
}

int http_server_run(http_server_t *srv) {
    int started = 0;
    for (int i = 0; i < srv->num_threads; i++) {
        if (pthread_create(&srv->threads[i], NULL, worker_thread, srv) != 0) {
            fprintf(stderr, "http: failed to create worker thread %d\n", i);
            break;
        }
        started++;
    }

    if (started == 0) {
        return -1;
    }

    while (*srv->running) {
        struct pollfd pfd;
        pfd.fd = srv->listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int pr = poll(&pfd, 1, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            continue;
        }
        if (pfd.revents & POLLIN) {
            int client_fd = accept(srv->listen_fd, NULL, NULL);
            if (client_fd < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                    continue;
                }
                if (!*srv->running) break;
                continue;
            }

            pthread_mutex_lock(&srv->mu);
            while (srv->q_count == HTTP_QUEUE_CAP && *srv->running) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 100000000L;
                if (ts.tv_nsec >= 1000000000L) {
                    ts.tv_sec += 1;
                    ts.tv_nsec -= 1000000000L;
                }
                pthread_cond_timedwait(&srv->not_full, &srv->mu, &ts);
            }
            if (!*srv->running) {
                pthread_mutex_unlock(&srv->mu);
                close(client_fd);
                break;
            }
            srv->queue[srv->q_tail] = client_fd;
            srv->q_tail = (srv->q_tail + 1) % HTTP_QUEUE_CAP;
            srv->q_count++;
            pthread_cond_signal(&srv->not_empty);
            pthread_mutex_unlock(&srv->mu);
        }
    }

    pthread_mutex_lock(&srv->mu);
    srv->shutdown = 1;
    pthread_cond_broadcast(&srv->not_empty);
    pthread_cond_broadcast(&srv->not_full);
    pthread_mutex_unlock(&srv->mu);

    for (int i = 0; i < started; i++) {
        pthread_join(srv->threads[i], NULL);
    }

    return 0;
}

void http_server_destroy(http_server_t *srv) {
    if (!srv) return;
    if (srv->listen_fd >= 0) {
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }
    while (srv->q_count > 0) {
        close(srv->queue[srv->q_head]);
        srv->q_head = (srv->q_head + 1) % HTTP_QUEUE_CAP;
        srv->q_count--;
    }
    pthread_cond_destroy(&srv->not_full);
    pthread_cond_destroy(&srv->not_empty);
    pthread_mutex_destroy(&srv->mu);
}
