#define _POSIX_C_SOURCE 200809L
#include "mpd.h"

#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

static void set_err(char *err, size_t err_sz, const char *msg) {
    if (err && err_sz > 0) {
        snprintf(err, err_sz, "%s", msg ? msg : "unknown error");
    }
}

static char *xstrdup(const char *s) {
    if (!s) return NULL;
    return strdup(s);
}

void mpd_song_init(mpd_song_t *s) {
    memset(s, 0, sizeof(*s));
    s->id = -1;
    s->pos = -1;
}

void mpd_song_free(mpd_song_t *s) {
    if (!s) return;
    free(s->file);
    free(s->title);
    free(s->artist);
    free(s->album);
    mpd_song_init(s);
}

void mpd_list_init(mpd_list_t *list) {
    memset(list, 0, sizeof(*list));
}

void mpd_list_free(mpd_list_t *list) {
    if (!list) return;
    for (size_t i = 0; i < list->song_count; i++) {
        mpd_song_free(&list->songs[i]);
    }
    free(list->songs);
    for (size_t i = 0; i < list->dir_count; i++) {
        free(list->dirs[i]);
    }
    free(list->dirs);
    mpd_list_init(list);
}

static int list_push_song(mpd_list_t *list, const mpd_song_t *song) {
    if (list->song_count == list->song_cap) {
        size_t new_cap = list->song_cap ? list->song_cap * 2 : 32;
        mpd_song_t *p = realloc(list->songs, new_cap * sizeof(*p));
        if (!p) return -1;
        list->songs = p;
        list->song_cap = new_cap;
    }
    list->songs[list->song_count++] = *song;
    return 0;
}

static char *dup_slice(const char *s, size_t len) {
    char *p = malloc(len + 1);
    if (!p) return NULL;
    memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

static int list_append_dir_owned(mpd_list_t *list, char *copy) {
    if (!copy) return -1;
    if (list->dir_count == list->dir_cap) {
        size_t new_cap = list->dir_cap ? list->dir_cap * 2 : 16;
        char **p = realloc(list->dirs, new_cap * sizeof(*p));
        if (!p) {
            free(copy);
            return -1;
        }
        list->dirs = p;
        list->dir_cap = new_cap;
    }
    list->dirs[list->dir_count++] = copy;
    return 0;
}

static int list_push_dir(mpd_list_t *list, const char *dir) {
    return list_append_dir_owned(list, xstrdup(dir));
}

static int list_contains_dir(const mpd_list_t *list, const char *dir, size_t dir_len) {
    for (size_t i = list->dir_count; i > 0; i--) {
        const char *existing = list->dirs[i - 1];
        if (existing && strlen(existing) == dir_len && memcmp(existing, dir, dir_len) == 0) {
            return 1;
        }
    }
    return 0;
}

static int list_push_dir_slice(mpd_list_t *list, const char *dir, size_t dir_len,
                               size_t max_items) {
    if (dir_len == 0 || list_contains_dir(list, dir, dir_len)) {
        return 0;
    }
    if (max_items > 0 && list->dir_count >= max_items) {
        return 0;
    }
    return list_append_dir_owned(list, dup_slice(dir, dir_len));
}

int mpd_escape_arg(strbuf_t *sb, const char *arg) {
    if (!arg) arg = "";
    for (const char *p = arg; *p; p++) {
        if (*p == '\r' || *p == '\n') {
            return -1;
        }
    }
    if (sb_append_len(sb, "\"", 1) != 0) return -1;
    for (const char *p = arg; *p; p++) {
        if (*p == '\\' || *p == '"') {
            if (sb_append_len(sb, "\\", 1) != 0) return -1;
        }
        if (sb_append_len(sb, p, 1) != 0) return -1;
    }
    return sb_append_len(sb, "\"", 1);
}

static void mpd_close_locked(mpd_client_t *c) {
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->connected = 0;
    c->rbuf_pos = 0;
    c->rbuf_len = 0;
}

static int set_socket_timeouts(int fd, int seconds) {
    struct timeval tv;
    tv.tv_sec = seconds;
    tv.tv_usec = 0;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) return -1;
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) != 0) return -1;
    return 0;
}

static int send_all_fd(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

/* Read one LF-terminated line into `line`, stripping trailing CR/LF.
 * Returns line length (>= 0) on success, or -1 on EOF/error/oversized line. */
static ssize_t read_line_locked(mpd_client_t *c, strbuf_t *line) {
    sb_reset(line);
    for (;;) {
        if (c->rbuf_pos < c->rbuf_len) {
            const char *start = c->rbuf + c->rbuf_pos;
            size_t avail = c->rbuf_len - c->rbuf_pos;
            const char *nl = memchr(start, '\n', avail);
            if (nl) {
                size_t chunk = (size_t)(nl - start);
                if (sb_append_len(line, start, chunk) != 0) return -1;
                c->rbuf_pos += chunk + 1;
                if (line->len > 0 && line->data[line->len - 1] == '\r') {
                    line->data[--line->len] = '\0';
                }
                return (ssize_t)line->len;
            }
            if (sb_append_len(line, start, avail) != 0) return -1;
            c->rbuf_pos = c->rbuf_len;
        }

        ssize_t n = recv(c->fd, c->rbuf, sizeof(c->rbuf), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        c->rbuf_pos = 0;
        c->rbuf_len = (size_t)n;
    }
}

static int mpd_read_response_locked(mpd_client_t *c, strbuf_t *out,
                                    char *err, size_t err_sz) {
    if (out) sb_reset(out);

    strbuf_t line;
    sb_init(&line);
    int rc = -1;

    for (;;) {
        ssize_t len = read_line_locked(c, &line);
        if (len < 0) {
            set_err(err, err_sz, "MPD connection lost while reading response");
            rc = -1;
            break;
        }
        const char *s = line.data ? line.data : "";
        if (strcmp(s, "OK") == 0) {
            rc = 0;
            break;
        }
        if (strncmp(s, "ACK ", 4) == 0) {
            set_err(err, err_sz, s);
            rc = 1;
            break;
        }
        if (out) {
            if (sb_append_len(out, s, (size_t)len) != 0 ||
                sb_append_len(out, "\n", 1) != 0) {
                set_err(err, err_sz, "MPD response exceeded memory limit");
                rc = -1;
                break;
            }
        }
    }

    sb_free(&line);
    return rc;
}

static int mpd_connect_locked(mpd_client_t *c, char *err, size_t err_sz) {
    mpd_close_locked(c);

    int fd = -1;
    if (c->host[0] == '/') {
        struct sockaddr_un addr;
        memset(&addr, 0, sizeof(addr));
        size_t host_len = strlen(c->host);
        if (host_len >= sizeof(addr.sun_path)) {
            set_err(err, err_sz, "MPD Unix socket path too long");
            return -1;
        }
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            set_err(err, err_sz, strerror(errno));
            return -1;
        }
        addr.sun_family = AF_UNIX;
        memcpy(addr.sun_path, c->host, host_len + 1);
        set_socket_timeouts(fd, 5);
        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            set_err(err, err_sz, strerror(errno));
            close(fd);
            return -1;
        }
    } else {
        struct addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;

        struct addrinfo *res = NULL;
        int gai = getaddrinfo(c->host, c->port, &hints, &res);
        if (gai != 0) {
            set_err(err, err_sz, gai_strerror(gai));
            return -1;
        }
        int last_errno = ECONNREFUSED;
        for (struct addrinfo *rp = res; rp; rp = rp->ai_next) {
            int s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
            if (s < 0) {
                last_errno = errno;
                continue;
            }
            set_socket_timeouts(s, 5);
            if (connect(s, rp->ai_addr, rp->ai_addrlen) == 0) {
                fd = s;
                break;
            }
            last_errno = errno;
            close(s);
        }
        freeaddrinfo(res);
        if (fd < 0) {
            set_err(err, err_sz, strerror(last_errno));
            return -1;
        }
    }

    c->fd = fd;
    c->connected = 1;
    c->rbuf_pos = 0;
    c->rbuf_len = 0;

    strbuf_t greet;
    sb_init(&greet);
    ssize_t glen = read_line_locked(c, &greet);
    if (glen < 0 || !greet.data || strncmp(greet.data, "OK MPD ", 7) != 0) {
        set_err(err, err_sz, "invalid MPD greeting");
        sb_free(&greet);
        mpd_close_locked(c);
        return -1;
    }
    sb_free(&greet);

    if (c->has_password) {
        strbuf_t cmd;
        sb_init(&cmd);
        if (sb_append(&cmd, "password ") != 0 ||
            mpd_escape_arg(&cmd, c->password) != 0 ||
            sb_append(&cmd, "\n") != 0) {
            sb_free(&cmd);
            set_err(err, err_sz, "invalid MPD password");
            mpd_close_locked(c);
            return -1;
        }
        if (send_all_fd(c->fd, cmd.data, cmd.len) != 0) {
            sb_free(&cmd);
            set_err(err, err_sz, "failed to send MPD password");
            mpd_close_locked(c);
            return -1;
        }
        sb_free(&cmd);

        int auth_rc = mpd_read_response_locked(c, NULL, err, err_sz);
        if (auth_rc != 0) {
            mpd_close_locked(c);
            return -1;
        }
    }

    return 0;
}

static int mpd_exec_locked(mpd_client_t *c, const char *cmd, strbuf_t *out,
                           char *err, size_t err_sz) {
    if (!cmd) {
        set_err(err, err_sz, "empty MPD command");
        return -1;
    }

    strbuf_t wire;
    sb_init(&wire);
    if (sb_append(&wire, cmd) != 0 || sb_append(&wire, "\n") != 0) {
        sb_free(&wire);
        set_err(err, err_sz, "command too large");
        return -1;
    }

    int rc = -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!c->connected || c->fd < 0) {
            if (mpd_connect_locked(c, err, err_sz) != 0) {
                rc = -1;
                break;
            }
        }
        if (send_all_fd(c->fd, wire.data, wire.len) != 0) {
            set_err(err, err_sz, "failed to write MPD command");
            mpd_close_locked(c);
            rc = -1;
            continue;
        }
        rc = mpd_read_response_locked(c, out, err, err_sz);
        if (rc == -1) {
            mpd_close_locked(c);
            continue;
        }
        break;
    }

    sb_free(&wire);
    return rc;
}

int mpd_client_init(mpd_client_t *c, const char *host, const char *port, const char *password) {
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    snprintf(c->host, sizeof(c->host), "%s", (host && *host) ? host : "127.0.0.1");
    snprintf(c->port, sizeof(c->port), "%s", (port && *port) ? port : "6600");
    if (password && *password) {
        snprintf(c->password, sizeof(c->password), "%s", password);
        c->has_password = 1;
    }
    if (pthread_mutex_init(&c->lock, NULL) != 0) {
        return -1;
    }
    return 0;
}

void mpd_client_destroy(mpd_client_t *c) {
    if (!c) return;
    pthread_mutex_lock(&c->lock);
    mpd_close_locked(c);
    pthread_mutex_unlock(&c->lock);
    pthread_mutex_destroy(&c->lock);
}

int mpd_exec(mpd_client_t *c, const char *cmd, strbuf_t *out, char *err, size_t err_sz) {
    pthread_mutex_lock(&c->lock);
    int rc = mpd_exec_locked(c, cmd, out, err, err_sz);
    pthread_mutex_unlock(&c->lock);
    return rc;
}

static int parse_kv_line(const char *line, size_t len, const char **key_out,
                         size_t *klen_out, const char **val_out, size_t *vlen_out) {
    const char *colon = memchr(line, ':', len);
    if (!colon) return 0;
    *key_out = line;
    *klen_out = (size_t)(colon - line);
    const char *v = colon + 1;
    size_t rem = len - (size_t)(v - line);
    while (rem > 0 && (*v == ' ' || *v == '\t')) {
        v++;
        rem--;
    }
    while (rem > 0 && (v[rem - 1] == '\r' || v[rem - 1] == '\n')) {
        rem--;
    }
    *val_out = v;
    *vlen_out = rem;
    return 1;
}

static int key_eq(const char *k, size_t klen, const char *lit) {
    size_t l = strlen(lit);
    return klen == l && memcmp(k, lit, l) == 0;
}

void mpd_parse_status(const char *resp, mpd_status_t *st) {
    memset(st, 0, sizeof(*st));
    snprintf(st->state, sizeof(st->state), "%s", "stop");
    st->volume = -1;
    st->song = -1;
    st->songid = -1;

    if (!resp) return;

    int has_elapsed = 0;
    int has_duration = 0;
    double fallback_elapsed = 0.0;
    double fallback_duration = 0.0;
    int has_time_pair = 0;

    const char *p = resp;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *k, *v;
        size_t klen, vlen;
        if (parse_kv_line(p, len, &k, &klen, &v, &vlen)) {
            char buf[64];
            size_t copy = vlen < sizeof(buf) - 1 ? vlen : sizeof(buf) - 1;
            memcpy(buf, v, copy);
            buf[copy] = '\0';

            if (key_eq(k, klen, "state")) {
                size_t slen = strlen(buf);
                if (slen >= sizeof(st->state)) slen = sizeof(st->state) - 1;
                memcpy(st->state, buf, slen);
                st->state[slen] = '\0';
            } else if (key_eq(k, klen, "volume")) {
                int val;
                if (parse_int(buf, &val) == 0) st->volume = val;
            } else if (key_eq(k, klen, "repeat")) {
                int val;
                if (parse_int(buf, &val) == 0) st->repeat = val;
            } else if (key_eq(k, klen, "random")) {
                int val;
                if (parse_int(buf, &val) == 0) st->random = val;
            } else if (key_eq(k, klen, "single")) {
                int val;
                if (parse_int(buf, &val) == 0) st->single = val;
            } else if (key_eq(k, klen, "consume")) {
                int val;
                if (parse_int(buf, &val) == 0) st->consume = val;
            } else if (key_eq(k, klen, "song")) {
                int val;
                if (parse_int(buf, &val) == 0) st->song = val;
            } else if (key_eq(k, klen, "songid")) {
                int val;
                if (parse_int(buf, &val) == 0) st->songid = val;
            } else if (key_eq(k, klen, "elapsed")) {
                double val;
                if (parse_double(buf, &val) == 0) {
                    st->elapsed = val;
                    has_elapsed = 1;
                }
            } else if (key_eq(k, klen, "duration")) {
                double val;
                if (parse_double(buf, &val) == 0) {
                    st->duration = val;
                    has_duration = 1;
                }
            } else if (key_eq(k, klen, "time")) {
                char *colon = strchr(buf, ':');
                if (colon) {
                    *colon = '\0';
                    double e = 0.0, d = 0.0;
                    if (parse_double(buf, &e) == 0 && parse_double(colon + 1, &d) == 0) {
                        fallback_elapsed = e;
                        fallback_duration = d;
                        has_time_pair = 1;
                    }
                }
            } else if (key_eq(k, klen, "playlist")) {
                errno = 0;
                char *end = NULL;
                long long val = strtoll(buf, &end, 10);
                if (errno == 0 && end != buf && *end == '\0') {
                    st->playlist = val;
                }
            } else if (key_eq(k, klen, "playlistlength")) {
                int val;
                if (parse_int(buf, &val) == 0) st->playlistlength = val;
            } else if (key_eq(k, klen, "updating_db")) {
                int val;
                if (parse_int(buf, &val) == 0) st->updating_db = val;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }

    if (has_time_pair) {
        if (!has_elapsed) st->elapsed = fallback_elapsed;
        if (!has_duration) st->duration = fallback_duration;
    }
}

static void apply_song_field(mpd_song_t *song, int *has_duration,
                             const char *k, size_t klen, const char *v, size_t vlen) {
    if (key_eq(k, klen, "Title")) {
        free(song->title);
        song->title = dup_slice(v, vlen);
    } else if (key_eq(k, klen, "Artist")) {
        free(song->artist);
        song->artist = dup_slice(v, vlen);
    } else if (key_eq(k, klen, "Album")) {
        free(song->album);
        song->album = dup_slice(v, vlen);
    } else if (key_eq(k, klen, "duration")) {
        char buf[64];
        size_t copy = vlen < sizeof(buf) - 1 ? vlen : sizeof(buf) - 1;
        memcpy(buf, v, copy);
        buf[copy] = '\0';
        double val;
        if (parse_double(buf, &val) == 0) {
            song->duration = val;
            *has_duration = 1;
        }
    } else if (key_eq(k, klen, "Time")) {
        if (!*has_duration) {
            char buf[64];
            size_t copy = vlen < sizeof(buf) - 1 ? vlen : sizeof(buf) - 1;
            memcpy(buf, v, copy);
            buf[copy] = '\0';
            double val;
            if (parse_double(buf, &val) == 0) {
                song->duration = val;
            }
        }
    } else if (key_eq(k, klen, "Id")) {
        char buf[32];
        size_t copy = vlen < sizeof(buf) - 1 ? vlen : sizeof(buf) - 1;
        memcpy(buf, v, copy);
        buf[copy] = '\0';
        int val;
        if (parse_int(buf, &val) == 0) song->id = val;
    } else if (key_eq(k, klen, "Pos")) {
        char buf[32];
        size_t copy = vlen < sizeof(buf) - 1 ? vlen : sizeof(buf) - 1;
        memcpy(buf, v, copy);
        buf[copy] = '\0';
        int val;
        if (parse_int(buf, &val) == 0) song->pos = val;
    }
}

void mpd_parse_song(const char *resp, mpd_song_t *song) {
    mpd_song_init(song);
    if (!resp) return;

    int has_duration = 0;
    const char *p = resp;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *k, *v;
        size_t klen, vlen;
        if (parse_kv_line(p, len, &k, &klen, &v, &vlen)) {
            if (key_eq(k, klen, "file")) {
                free(song->file);
                song->file = dup_slice(v, vlen);
            } else {
                apply_song_field(song, &has_duration, k, klen, v, vlen);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
}

typedef enum {
    ITEM_NONE = 0,
    ITEM_FILE,
    ITEM_DIR,
    ITEM_PLAYLIST
} mpd_item_kind_t;

static int parse_items_internal(const char *resp, mpd_list_t *list,
                                size_t max_items, int include_dirs) {
    mpd_list_init(list);
    if (!resp) return 0;

    mpd_item_kind_t kind = ITEM_NONE;
    mpd_song_t cur;
    mpd_song_init(&cur);
    int has_duration = 0;
    int rc = 0;

    const char *p = resp;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *k, *v;
        size_t klen, vlen;
        if (parse_kv_line(p, len, &k, &klen, &v, &vlen)) {
            if (key_eq(k, klen, "file")) {
                if (kind == ITEM_FILE && cur.file) {
                    if (max_items > 0 && list->song_count >= max_items) {
                        mpd_song_free(&cur);
                        kind = ITEM_NONE;
                        break;
                    }
                    if (list_push_song(list, &cur) != 0) {
                        mpd_song_free(&cur);
                        rc = -1;
                        break;
                    }
                    mpd_song_init(&cur);
                }
                if (max_items > 0 && list->song_count >= max_items) {
                    kind = ITEM_NONE;
                    break;
                }
                kind = ITEM_FILE;
                has_duration = 0;
                cur.file = dup_slice(v, vlen);
                if (!cur.file) {
                    rc = -1;
                    break;
                }
            } else if (key_eq(k, klen, "directory")) {
                if (kind == ITEM_FILE && cur.file) {
                    if (max_items == 0 || list->song_count < max_items) {
                        if (list_push_song(list, &cur) != 0) {
                            mpd_song_free(&cur);
                            rc = -1;
                            break;
                        }
                    } else {
                        mpd_song_free(&cur);
                    }
                    mpd_song_init(&cur);
                }
                kind = ITEM_DIR;
                if (include_dirs && (max_items == 0 || list->dir_count < max_items)) {
                    char *dir = dup_slice(v, vlen);
                    if (!dir || list_push_dir(list, dir) != 0) {
                        free(dir);
                        rc = -1;
                        break;
                    }
                    free(dir);
                }
            } else if (key_eq(k, klen, "playlist")) {
                if (kind == ITEM_FILE && cur.file) {
                    if (max_items == 0 || list->song_count < max_items) {
                        if (list_push_song(list, &cur) != 0) {
                            mpd_song_free(&cur);
                            rc = -1;
                            break;
                        }
                    } else {
                        mpd_song_free(&cur);
                    }
                    mpd_song_init(&cur);
                }
                kind = ITEM_PLAYLIST;
            } else if (kind == ITEM_FILE) {
                apply_song_field(&cur, &has_duration, k, klen, v, vlen);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }

    if (rc == 0 && kind == ITEM_FILE && cur.file) {
        if (max_items == 0 || list->song_count < max_items) {
            if (list_push_song(list, &cur) != 0) {
                mpd_song_free(&cur);
                rc = -1;
            }
        } else {
            mpd_song_free(&cur);
        }
    } else {
        mpd_song_free(&cur);
    }

    if (rc != 0) {
        mpd_list_free(list);
    }
    return rc;
}

int mpd_parse_song_list(const char *resp, mpd_list_t *list, size_t max_items) {
    return parse_items_internal(resp, list, max_items, 0);
}

int mpd_parse_lsinfo(const char *resp, mpd_list_t *list, size_t max_items) {
    return parse_items_internal(resp, list, max_items, 1);
}

int mpd_get_status_and_current(mpd_client_t *c, mpd_status_t *st, mpd_song_t *cur,
                               int *has_current, char *err, size_t err_sz) {
    *has_current = 0;
    mpd_song_init(cur);

    strbuf_t resp;
    sb_init(&resp);

    pthread_mutex_lock(&c->lock);
    int rc = mpd_exec_locked(c, "status", &resp, err, err_sz);
    if (rc != 0) {
        pthread_mutex_unlock(&c->lock);
        sb_free(&resp);
        return rc;
    }
    mpd_parse_status(resp.data ? resp.data : "", st);

    rc = mpd_exec_locked(c, "currentsong", &resp, err, err_sz);
    pthread_mutex_unlock(&c->lock);

    if (rc == 0) {
        mpd_parse_song(resp.data ? resp.data : "", cur);
        if (cur->file && cur->file[0] != '\0') {
            *has_current = 1;
        } else {
            mpd_song_free(cur);
        }
    }

    sb_free(&resp);
    return rc;
}

int mpd_get_queue(mpd_client_t *c, mpd_list_t *list, char *err, size_t err_sz) {
    strbuf_t resp;
    sb_init(&resp);
    int rc = mpd_exec(c, "playlistinfo", &resp, err, err_sz);
    if (rc == 0) {
        if (mpd_parse_song_list(resp.data ? resp.data : "", list, 0) != 0) {
            set_err(err, err_sz, "out of memory parsing queue");
            rc = -1;
        }
    }
    sb_free(&resp);
    return rc;
}

int mpd_browse(mpd_client_t *c, const char *path, mpd_list_t *list,
               char *err, size_t err_sz) {
    strbuf_t cmd;
    sb_init(&cmd);
    if (sb_append(&cmd, "lsinfo ") != 0 || mpd_escape_arg(&cmd, path ? path : "") != 0) {
        sb_free(&cmd);
        set_err(err, err_sz, "invalid path argument");
        return -2;
    }

    strbuf_t resp;
    sb_init(&resp);
    int rc = mpd_exec(c, cmd.data, &resp, err, err_sz);
    if (rc == 0) {
        if (mpd_parse_lsinfo(resp.data ? resp.data : "", list, 0) != 0) {
            set_err(err, err_sz, "out of memory parsing directory listing");
            rc = -1;
        }
    }
    sb_free(&resp);
    sb_free(&cmd);
    return rc;
}

static int list_contains_file(const mpd_list_t *list, const char *file) {
    if (!file) return 0;
    for (size_t i = 0; i < list->song_count; i++) {
        if (list->songs[i].file && strcmp(list->songs[i].file, file) == 0) {
            return 1;
        }
    }
    return 0;
}

static int contains_icase(const char *haystack, size_t hlen,
                          const char *needle, size_t nlen) {
    if (nlen == 0 || nlen > hlen) {
        return 0;
    }
    for (size_t i = 0; i <= hlen - nlen; i++) {
        size_t j = 0;
        while (j < nlen &&
               tolower((unsigned char)haystack[i + j]) ==
               tolower((unsigned char)needle[j])) {
            j++;
        }
        if (j == nlen) {
            return 1;
        }
    }
    return 0;
}

static int cmp_dir_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    int r = strcasecmp(sa, sb);
    return r != 0 ? r : strcmp(sa, sb);
}

static int collect_matching_dirs(mpd_list_t *list, const char *rec_file,
                                 size_t rec_file_len, const char *query,
                                 size_t qlen, int query_has_slash,
                                 int has_album, int album_matches,
                                 int has_album_artist, int album_artist_matches,
                                 int artist_matches, size_t max_items) {
    size_t parent_len = 0;
    for (size_t i = rec_file_len; i > 0; i--) {
        if (rec_file[i - 1] == '/') {
            parent_len = i - 1;
            break;
        }
    }
    if (parent_len == 0) {
        return 0;
    }

    size_t seg_start = 0;
    for (size_t i = 0; i <= parent_len; i++) {
        if (rec_file[i] == '/') {
            size_t seg_end = i;
            if (seg_end > seg_start) {
                int matched = 0;
                if (!query_has_slash) {
                    matched = contains_icase(rec_file + seg_start,
                                             seg_end - seg_start, query, qlen);
                } else {
                    size_t prefix_len = seg_start > 0 ? seg_start - 1 : 0;
                    matched = contains_icase(rec_file, seg_end, query, qlen) &&
                              !contains_icase(rec_file, prefix_len, query, qlen);
                }
                if (matched) {
                    if (list_push_dir_slice(list, rec_file, seg_end, max_items) != 0) {
                        return -1;
                    }
                }
            }
            seg_start = i + 1;
        }
    }

    if (album_matches ||
        (has_album && (album_artist_matches || (!has_album_artist && artist_matches)))) {
        if (list_push_dir_slice(list, rec_file, parent_len, max_items) != 0) {
            return -1;
        }
    }

    return 0;
}

typedef struct {
    const char *rec_file;
    size_t rec_file_len;
    int have_song;
    mpd_song_t cur;
    int has_duration;
    int has_album;
    int album_matches;
    int has_album_artist;
    int album_artist_matches;
    int artist_matches;
} search_rec_state_t;

static void search_rec_reset(search_rec_state_t *st) {
    st->rec_file = NULL;
    st->rec_file_len = 0;
    st->have_song = 0;
    mpd_song_init(&st->cur);
    st->has_duration = 0;
    st->has_album = 0;
    st->album_matches = 0;
    st->has_album_artist = 0;
    st->album_artist_matches = 0;
    st->artist_matches = 0;
}

static int flush_search_record(search_rec_state_t *st, mpd_list_t *list,
                               const char *query, size_t qlen,
                               int query_has_slash, size_t max_items) {
    int rc = 0;
    if (st->rec_file && st->rec_file_len > 0 &&
        (max_items == 0 || list->dir_count < max_items)) {
        if (collect_matching_dirs(list, st->rec_file, st->rec_file_len,
                                  query, qlen, query_has_slash,
                                  st->has_album, st->album_matches,
                                  st->has_album_artist, st->album_artist_matches,
                                  st->artist_matches, max_items) != 0) {
            rc = -1;
        }
    }

    if (st->have_song && st->cur.file) {
        if (rc == 0 && (max_items == 0 || list->song_count < max_items) &&
            !list_contains_file(list, st->cur.file)) {
            if (list_push_song(list, &st->cur) != 0) {
                mpd_song_free(&st->cur);
                rc = -1;
            } else {
                mpd_song_init(&st->cur);
            }
        } else {
            mpd_song_free(&st->cur);
        }
    } else {
        mpd_song_free(&st->cur);
    }

    search_rec_reset(st);
    return rc;
}

int mpd_merge_search_response(const char *resp, const char *query,
                              mpd_list_t *list, size_t max_items) {
    if (!resp || !query || !*query) {
        return 0;
    }

    size_t qlen = strlen(query);
    int query_has_slash = memchr(query, '/', qlen) != NULL;

    search_rec_state_t st;
    search_rec_reset(&st);
    int rc = 0;

    const char *p = resp;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *k, *v;
        size_t klen, vlen;
        if (parse_kv_line(p, len, &k, &klen, &v, &vlen)) {
            if (key_eq(k, klen, "file")) {
                if (flush_search_record(&st, list, query, qlen,
                                        query_has_slash, max_items) != 0) {
                    rc = -1;
                    break;
                }
                st.rec_file = v;
                st.rec_file_len = vlen;
                if (max_items == 0 || list->song_count < max_items) {
                    st.cur.file = dup_slice(v, vlen);
                    if (!st.cur.file) {
                        rc = -1;
                        break;
                    }
                    st.have_song = 1;
                }
            } else if (key_eq(k, klen, "directory") || key_eq(k, klen, "playlist")) {
                if (flush_search_record(&st, list, query, qlen,
                                        query_has_slash, max_items) != 0) {
                    rc = -1;
                    break;
                }
            } else if (st.rec_file != NULL) {
                if (st.have_song) {
                    apply_song_field(&st.cur, &st.has_duration, k, klen, v, vlen);
                }
                if (key_eq(k, klen, "Album")) {
                    if (vlen > 0) st.has_album = 1;
                    if (contains_icase(v, vlen, query, qlen)) st.album_matches = 1;
                } else if (key_eq(k, klen, "AlbumArtist")) {
                    if (vlen > 0) st.has_album_artist = 1;
                    if (contains_icase(v, vlen, query, qlen)) st.album_artist_matches = 1;
                } else if (key_eq(k, klen, "Artist")) {
                    if (contains_icase(v, vlen, query, qlen)) st.artist_matches = 1;
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }

    if (rc == 0) {
        if (flush_search_record(&st, list, query, qlen,
                                query_has_slash, max_items) != 0) {
            rc = -1;
        }
    } else {
        mpd_song_free(&st.cur);
    }

    if (rc == 0 && list->dir_count > 1) {
        qsort(list->dirs, list->dir_count, sizeof(list->dirs[0]), cmp_dir_ptr);
    }
    return rc;
}

int mpd_search(mpd_client_t *c, const char *query, mpd_list_t *list,
               size_t max_items, char *err, size_t err_sz) {
    if (!query || !*query) {
        set_err(err, err_sz, "search query must not be empty");
        return -2;
    }
    mpd_list_init(list);

    strbuf_t cmd_any, cmd_file;
    sb_init(&cmd_any);
    sb_init(&cmd_file);
    if (sb_append(&cmd_any, "search any ") != 0 || mpd_escape_arg(&cmd_any, query) != 0 ||
        sb_append(&cmd_file, "search filename ") != 0 || mpd_escape_arg(&cmd_file, query) != 0) {
        sb_free(&cmd_any);
        sb_free(&cmd_file);
        set_err(err, err_sz, "invalid search query");
        return -2;
    }

    strbuf_t resp;
    sb_init(&resp);

    pthread_mutex_lock(&c->lock);
    int rc = mpd_exec_locked(c, cmd_any.data, &resp, err, err_sz);
    if (rc == 0) {
        if (mpd_merge_search_response(resp.data ? resp.data : "", query, list, max_items) != 0) {
            mpd_list_free(list);
            set_err(err, err_sz, "out of memory parsing search results");
            rc = -1;
        }
    }
    if (rc == 0 &&
        (max_items == 0 || list->song_count < max_items || list->dir_count < max_items)) {
        int rc2 = mpd_exec_locked(c, cmd_file.data, &resp, err, err_sz);
        if (rc2 == 0) {
            if (mpd_merge_search_response(resp.data ? resp.data : "", query,
                                          list, max_items) != 0) {
                mpd_list_free(list);
                set_err(err, err_sz, "out of memory parsing search results");
                rc = -1;
            }
        }
    }
    pthread_mutex_unlock(&c->lock);

    sb_free(&resp);
    sb_free(&cmd_any);
    sb_free(&cmd_file);
    return rc;
}

int mpd_play(mpd_client_t *c, char *err, size_t err_sz) {
    return mpd_exec(c, "play", NULL, err, err_sz);
}

int mpd_playid(mpd_client_t *c, int id, char *err, size_t err_sz) {
    if (id < 0) {
        set_err(err, err_sz, "invalid song id");
        return -2;
    }
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "playid %d", id);
    return mpd_exec(c, cmd, NULL, err, err_sz);
}

int mpd_pause(mpd_client_t *c, int state, char *err, size_t err_sz) {
    if (state < -1 || state > 1) {
        set_err(err, err_sz, "invalid pause state");
        return -2;
    }
    if (state < 0) {
        return mpd_exec(c, "pause", NULL, err, err_sz);
    }
    char cmd[32];
    snprintf(cmd, sizeof(cmd), "pause %d", state);
    return mpd_exec(c, cmd, NULL, err, err_sz);
}

int mpd_stop(mpd_client_t *c, char *err, size_t err_sz) {
    return mpd_exec(c, "stop", NULL, err, err_sz);
}

int mpd_next(mpd_client_t *c, char *err, size_t err_sz) {
    return mpd_exec(c, "next", NULL, err, err_sz);
}

int mpd_prev(mpd_client_t *c, char *err, size_t err_sz) {
    return mpd_exec(c, "previous", NULL, err, err_sz);
}

int mpd_seek(mpd_client_t *c, double seconds, char *err, size_t err_sz) {
    if (seconds < 0.0) {
        set_err(err, err_sz, "seek time must be >= 0");
        return -2;
    }
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "seekcur %.3f", seconds);
    return mpd_exec(c, cmd, NULL, err, err_sz);
}

int mpd_setvol(mpd_client_t *c, int vol, char *err, size_t err_sz) {
    if (vol < 0 || vol > 100) {
        set_err(err, err_sz, "volume must be between 0 and 100");
        return -2;
    }
    char cmd[32];
    snprintf(cmd, sizeof(cmd), "setvol %d", vol);
    return mpd_exec(c, cmd, NULL, err, err_sz);
}

int mpd_set_mode(mpd_client_t *c, const char *mode, int state, char *err, size_t err_sz) {
    if (!mode || (state != 0 && state != 1)) {
        set_err(err, err_sz, "invalid mode or state");
        return -2;
    }
    if (strcmp(mode, "repeat") != 0 && strcmp(mode, "random") != 0 &&
        strcmp(mode, "consume") != 0 && strcmp(mode, "single") != 0) {
        set_err(err, err_sz, "mode must be repeat, random, consume, or single");
        return -2;
    }
    char cmd[32];
    snprintf(cmd, sizeof(cmd), "%s %d", mode, state);
    return mpd_exec(c, cmd, NULL, err, err_sz);
}

int mpd_add(mpd_client_t *c, const char *uri, char *err, size_t err_sz) {
    if (!uri || !*uri) {
        set_err(err, err_sz, "uri must not be empty");
        return -2;
    }
    strbuf_t cmd;
    sb_init(&cmd);
    if (sb_append(&cmd, "add ") != 0 || mpd_escape_arg(&cmd, uri) != 0) {
        sb_free(&cmd);
        set_err(err, err_sz, "invalid uri");
        return -2;
    }
    int rc = mpd_exec(c, cmd.data, NULL, err, err_sz);
    sb_free(&cmd);
    return rc;
}

int mpd_add_and_play(mpd_client_t *c, const char *uri, char *err, size_t err_sz) {
    if (!uri || !*uri) {
        set_err(err, err_sz, "uri must not be empty");
        return -2;
    }
    strbuf_t cmd;
    sb_init(&cmd);
    if (sb_append(&cmd, "addid ") != 0 || mpd_escape_arg(&cmd, uri) != 0) {
        sb_free(&cmd);
        set_err(err, err_sz, "invalid uri");
        return -2;
    }

    strbuf_t resp;
    sb_init(&resp);

    pthread_mutex_lock(&c->lock);
    int rc = mpd_exec_locked(c, cmd.data, &resp, err, err_sz);
    if (rc == 0) {
        int added_id = -1;
        if (resp.data && strncmp(resp.data, "Id:", 3) == 0) {
            const char *p = resp.data + 3;
            while (*p == ' ' || *p == '\t') p++;
            char buf[32];
            size_t i = 0;
            while (p[i] && p[i] != '\n' && p[i] != '\r' && i + 1 < sizeof(buf)) {
                buf[i] = p[i];
                i++;
            }
            buf[i] = '\0';
            parse_int(buf, &added_id);
        }
        if (added_id >= 0) {
            char play_cmd[64];
            snprintf(play_cmd, sizeof(play_cmd), "playid %d", added_id);
            rc = mpd_exec_locked(c, play_cmd, NULL, err, err_sz);
        } else {
            set_err(err, err_sz, "failed to parse added song id");
            rc = 1;
        }
    }
    pthread_mutex_unlock(&c->lock);

    sb_free(&resp);
    sb_free(&cmd);
    return rc;
}

int mpd_deleteid(mpd_client_t *c, int id, char *err, size_t err_sz) {
    if (id < 0) {
        set_err(err, err_sz, "invalid song id");
        return -2;
    }
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "deleteid %d", id);
    return mpd_exec(c, cmd, NULL, err, err_sz);
}

int mpd_moveid(mpd_client_t *c, int id, int to_pos, char *err, size_t err_sz) {
    if (id < 0 || to_pos < 0) {
        set_err(err, err_sz, "invalid id or target position");
        return -2;
    }
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "moveid %d %d", id, to_pos);
    return mpd_exec(c, cmd, NULL, err, err_sz);
}

int mpd_clear(mpd_client_t *c, char *err, size_t err_sz) {
    return mpd_exec(c, "clear", NULL, err, err_sz);
}

int mpd_shuffle(mpd_client_t *c, char *err, size_t err_sz) {
    return mpd_exec(c, "shuffle", NULL, err, err_sz);
}

int mpd_update(mpd_client_t *c, char *err, size_t err_sz) {
    return mpd_exec(c, "update", NULL, err, err_sz);
}

void mpd_playlists_init(mpd_playlists_t *pl) {
    memset(pl, 0, sizeof(*pl));
}

void mpd_playlists_free(mpd_playlists_t *pl) {
    if (!pl) return;
    for (size_t i = 0; i < pl->count; i++) {
        free(pl->items[i].name);
        free(pl->items[i].last_modified);
    }
    free(pl->items);
    mpd_playlists_init(pl);
}

static int playlists_push(mpd_playlists_t *pl, const mpd_playlist_t *item) {
    if (pl->count == pl->cap) {
        size_t new_cap = pl->cap ? pl->cap * 2 : 16;
        mpd_playlist_t *p = realloc(pl->items, new_cap * sizeof(*p));
        if (!p) return -1;
        pl->items = p;
        pl->cap = new_cap;
    }
    pl->items[pl->count++] = *item;
    return 0;
}

int mpd_parse_playlists(const char *resp, mpd_playlists_t *pl) {
    mpd_playlists_init(pl);
    if (!resp) return 0;

    mpd_playlist_t cur = {NULL, NULL};
    int rc = 0;

    const char *p = resp;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *k, *v;
        size_t klen, vlen;
        if (parse_kv_line(p, len, &k, &klen, &v, &vlen)) {
            if (key_eq(k, klen, "playlist")) {
                if (cur.name) {
                    if (playlists_push(pl, &cur) != 0) {
                        free(cur.name);
                        free(cur.last_modified);
                        cur.name = NULL;
                        cur.last_modified = NULL;
                        rc = -1;
                        break;
                    }
                    cur.name = NULL;
                    cur.last_modified = NULL;
                }
                cur.name = dup_slice(v, vlen);
                if (!cur.name) {
                    rc = -1;
                    break;
                }
            } else if (key_eq(k, klen, "Last-Modified") && cur.name) {
                free(cur.last_modified);
                cur.last_modified = dup_slice(v, vlen);
                if (!cur.last_modified) {
                    free(cur.name);
                    cur.name = NULL;
                    rc = -1;
                    break;
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }

    if (rc == 0 && cur.name) {
        if (playlists_push(pl, &cur) != 0) {
            free(cur.name);
            free(cur.last_modified);
            rc = -1;
        }
    } else {
        free(cur.name);
        free(cur.last_modified);
    }

    if (rc != 0) {
        mpd_playlists_free(pl);
    }
    return rc;
}

static int valid_playlist_name(const char *name) {
    if (!name || !*name) return 0;
    for (const char *p = name; *p; p++) {
        if (*p == '/' || *p == '\r' || *p == '\n') {
            return 0;
        }
    }
    return 1;
}

static int build_playlist_cmd(strbuf_t *cmd, const char *verb, const char *name,
                              char *err, size_t err_sz) {
    if (!valid_playlist_name(name)) {
        set_err(err, err_sz, "invalid playlist name");
        return -2;
    }
    sb_init(cmd);
    if (sb_append(cmd, verb) != 0 || sb_append(cmd, " ") != 0 ||
        mpd_escape_arg(cmd, name) != 0) {
        sb_free(cmd);
        set_err(err, err_sz, "invalid playlist name");
        return -2;
    }
    return 0;
}

int mpd_list_playlists(mpd_client_t *c, mpd_playlists_t *pl, char *err, size_t err_sz) {
    strbuf_t resp;
    sb_init(&resp);
    int rc = mpd_exec(c, "listplaylists", &resp, err, err_sz);
    if (rc == 0) {
        if (mpd_parse_playlists(resp.data ? resp.data : "", pl) != 0) {
            set_err(err, err_sz, "out of memory parsing playlists");
            rc = -1;
        }
    }
    sb_free(&resp);
    return rc;
}

int mpd_get_playlist_tracks(mpd_client_t *c, const char *name, mpd_list_t *list,
                            char *err, size_t err_sz) {
    strbuf_t cmd;
    int rc = build_playlist_cmd(&cmd, "listplaylistinfo", name, err, err_sz);
    if (rc != 0) return rc;

    strbuf_t resp;
    sb_init(&resp);
    rc = mpd_exec(c, cmd.data, &resp, err, err_sz);
    if (rc == 0) {
        if (mpd_parse_song_list(resp.data ? resp.data : "", list, 0) != 0) {
            set_err(err, err_sz, "out of memory parsing playlist tracks");
            rc = -1;
        }
    }
    sb_free(&resp);
    sb_free(&cmd);
    return rc;
}

int mpd_load_playlist(mpd_client_t *c, const char *name, int replace,
                      char *err, size_t err_sz) {
    strbuf_t cmd;
    int rc = build_playlist_cmd(&cmd, "load", name, err, err_sz);
    if (rc != 0) return rc;

    if (!replace) {
        rc = mpd_exec(c, cmd.data, NULL, err, err_sz);
        sb_free(&cmd);
        return rc;
    }

    pthread_mutex_lock(&c->lock);
    rc = mpd_exec_locked(c, "clear", NULL, err, err_sz);
    if (rc == 0) {
        rc = mpd_exec_locked(c, cmd.data, NULL, err, err_sz);
    }
    if (rc == 0) {
        rc = mpd_exec_locked(c, "play", NULL, err, err_sz);
    }
    pthread_mutex_unlock(&c->lock);

    sb_free(&cmd);
    return rc;
}

int mpd_save_playlist(mpd_client_t *c, const char *name, int overwrite,
                      char *err, size_t err_sz) {
    strbuf_t save_cmd;
    int rc = build_playlist_cmd(&save_cmd, "save", name, err, err_sz);
    if (rc != 0) return rc;

    if (!overwrite) {
        rc = mpd_exec(c, save_cmd.data, NULL, err, err_sz);
        sb_free(&save_cmd);
        return rc;
    }

    strbuf_t rm_cmd;
    rc = build_playlist_cmd(&rm_cmd, "rm", name, err, err_sz);
    if (rc != 0) {
        sb_free(&save_cmd);
        return rc;
    }

    pthread_mutex_lock(&c->lock);
    rc = mpd_exec_locked(c, rm_cmd.data, NULL, err, err_sz);
    if (rc == 1) {
        /* Ignore ACK if playlist did not previously exist */
        if (err && err_sz > 0) err[0] = '\0';
        rc = 0;
    }
    if (rc == 0) {
        rc = mpd_exec_locked(c, save_cmd.data, NULL, err, err_sz);
    }
    pthread_mutex_unlock(&c->lock);

    sb_free(&rm_cmd);
    sb_free(&save_cmd);
    return rc;
}

int mpd_delete_playlist(mpd_client_t *c, const char *name, char *err, size_t err_sz) {
    strbuf_t cmd;
    int rc = build_playlist_cmd(&cmd, "rm", name, err, err_sz);
    if (rc != 0) return rc;

    rc = mpd_exec(c, cmd.data, NULL, err, err_sz);
    sb_free(&cmd);
    return rc;
}

int mpd_playlist_delete_track(mpd_client_t *c, const char *name, int pos,
                              char *err, size_t err_sz) {
    if (pos < 0) {
        set_err(err, err_sz, "invalid track position");
        return -2;
    }
    strbuf_t cmd;
    int rc = build_playlist_cmd(&cmd, "playlistdelete", name, err, err_sz);
    if (rc != 0) return rc;

    if (sb_appendf(&cmd, " %d", pos) != 0) {
        sb_free(&cmd);
        set_err(err, err_sz, "command too large");
        return -2;
    }
    rc = mpd_exec(c, cmd.data, NULL, err, err_sz);
    sb_free(&cmd);
    return rc;
}
